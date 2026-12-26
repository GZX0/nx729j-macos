"""Use synthetic commands only, even when running the tests on macOS."""
import os
from pathlib import Path
import shutil
import subprocess
import unittest


SOURCE = Path(__file__).resolve().parents[1] / "scripts/nx729j-rm8.sh"
SHELL = (shutil.which("sh") if os.name != "nt" else
         shutil.which("bash", path=str(Path(os.environ["ProgramFiles"]) / "Git/bin")))
STUBS = r"""
board() { test "$*" = kern.rm8 || exit 2; echo "board=ready"; }
account() { test "$*" = "-un" || exit 2; echo "private-local-name"; }
token_query() {
    test "$#" = 2 && test "$1" = "-secureTokenStatus" && test "$2" = private-local-name || exit 2
    echo "private prefix Secure token is $TOKEN for user private-local-name" >&2
    return "$TOKEN_RC"
}
events() {
    test "$*" != "" && test "$1" = show || exit 2
    printf '%s\n' "$EVENTS"
    echo 'private-error' >&2
    return "$EVENT_RC"
}
"""


@unittest.skipUnless(SHELL, "requires sh and /usr/bin/awk (Git Bash on Windows)")
class ManualDiagnostics(unittest.TestCase):
    def report(self, logs, *, token="DISABLED", token_rc=0, event_rc=0, window=""):
        script = SOURCE.read_text("ascii")
        for tool, stub in (("/usr/sbin/sysctl", "board"), ("/usr/sbin/sysadminctl", "token_query"),
                           ("/usr/bin/id", "account"), ("/usr/bin/log", "events")):
            self.assertEqual(script.count(tool), 1)
            script = script.replace(tool, stub)
        env = {k: os.environ[k] for k in ("PATH", "SystemRoot", "TEMP", "TMP") if k in os.environ}
        env.update(EVENTS=logs, TOKEN=token, TOKEN_RC=str(token_rc), EVENT_RC=str(event_rc))
        result = subprocess.run([SHELL, "-c", STUBS + script, "rm8", window], input="", capture_output=True,
                                text=True, env=env, timeout=10)
        self.assertEqual(result.stderr, "")
        self.assertEqual(result.returncode, int(event_rc != 0))
        self.assertNotIn("private", result.stdout)
        self.assertTrue(result.stdout.startswith("board=ready\n"))
        return result.stdout

    def test_sep(self):
        text = self.report("""AccountPolicy: Password change allowed.
Adding first SEP credential on the system
Failed creating new AKS verifier [private-value]: 0xe00002c7
Failed to add/update SEP credential
ODRecordChangePassword failed with result ODErrorCredentialsOperationFailed""")
        self.assertEqual(text, "board=ready\n"
                         "logs=10m policy_allow=1 policy_reject=0 generic_fail=1\n"
                         "change=1 change_fail=1 verify=0 verify_fail=0\n"
                         "first_sep=1 sep_fail=1 verifier_fail=1\n"
                         "unsupported=1 not_ready=0 permission=0 unknown=0\n"
                         "unlock_fail=0 unlock_eilseq=0\ntoken=disabled\n")

    def test_verifier_alone_is_not_a_change(self):
        text = self.report("Failed creating new AKS verifier [private]: <private>", window="2")
        self.assertIn("logs=2m", text)
        self.assertIn("change=0 change_fail=0 verify=0 verify_fail=0", text)
        self.assertIn("verifier_fail=1\nunsupported=0 not_ready=0 permission=0 unknown=1", text)
        mixed = self.report("ODRecordVerifyPasswordWithOptions failed\nODErrorCredentialsOperationFailed\n" +
                            "\n".join("Failed creating new AKS verifier [private]: " + code for code in
                                      ("0xe00002d8", "3758097095", "-536870201", "-536870184", "e00002c1",
                                       "0xe00002e2", "<private>", "0xe00002c70", "0xe00002c7 private")),
                            window="private")
        self.assertIn("logs=10m", mixed)
        self.assertIn("generic_fail=1\nchange=0 change_fail=0 verify=1 verify_fail=1", mixed)
        self.assertIn("unsupported=2 not_ready=2 permission=2 unknown=3", mixed)

    def test_apfs_and_policy(self):
        text = self.report("""APFSVolumeSetUnlockRecord failed errno=92
APFSVolumeSetUnlockRecord returned EILSEQ (92)
APFSVolumeSetUnlockRecord success pid=92
Password change not allowed
Failed creating new AKS verifier: 0xe00002c70
private-value: 0xe00002c7 EILSEQ 92""", token="ENABLED")
        self.assertIn("token=enabled", text)
        self.assertIn("policy_allow=0 policy_reject=1 generic_fail=0", text)
        self.assertIn("verifier_fail=1\nunsupported=0", text)
        self.assertIn("unlock_fail=2 unlock_eilseq=2", text)

    def test_no_hits_and_incomplete_read(self):
        text = self.report("", token="UNKNOWN")
        self.assertIn("logs=10m", text)
        self.assertIn("token=unknown", text)
        text = self.report("private-log\nrm8-status=0\nPassword change allowed.", event_rc=1, token_rc=1)
        self.assertEqual(text, "board=ready\nlogs=unavailable\ntoken=unknown\n")
