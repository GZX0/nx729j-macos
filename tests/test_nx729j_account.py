"""Run only synthetic account commands, including on macOS."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHELL = (shutil.which("sh") if os.name != "nt" else
         shutil.which("bash", path=str(Path(os.environ["ProgramFiles"]) / "Git/bin")))
MOCKS = r"""
exec 3>&1
pass=0
written=no
name=private-local-name
active() { [ "$MODE" = "$1" ] && [ "$pass" = "$WHEN" ]; }
mock_id() {
    case "$1" in
        -u) if active root; then echo 0; elif active service; then echo 200; else echo 501; fi ;;
        -ur) if active real; then echo 502; else echo 501; fi ;;
        -un) if active unsafe; then echo '../wrong'; else echo "$name"; fi ;;
        *) return 2 ;;
    esac
}
mock_launchctl() {
    [ "$*" = managername ] || return 2
    if active background || [ -n "${SIMULATE_SSH-}" ]; then echo Background; else echo Aqua; fi
}
mock_sysctl() {
    [ "$*" = '-n kern.rm8' ] || return 2
    if active wrong_board; then return 1; fi
    if active storage; then echo 'NX729J data writes=1 errors=1 read_errors=0'
    else echo 'NX729J data writes=431 errors=0 read_errors=0'; fi
}
mock_fdesetup() {
    [ "$*" = status ] || return 2
    if active encrypted; then echo 'FileVault is On.'
    elif active fv_bad; then echo 'FileVault is Off.'; return 1
    else echo 'FileVault is Off.'; fi
}
mock_profiles() {
    [ "$*" = 'status -type enrollment' ] || return 2
    if active mdm_unknown; then echo 'Not available'; return 0; fi
    if active dep; then echo 'Enrolled via DEP: Yes'; else echo 'Enrolled via DEP: No'; fi
    if active mdm; then echo 'MDM enrollment: Yes'; else echo 'MDM enrollment: No'; fi
}
mock_sysadminctl() {
    [ "$*" = "-secureTokenStatus $name" ] || return 2
    if active locked; then echo "Secure token is ENABLED for user $name" >&2; return 0; fi
    if active unknown; then echo 'UNKNOWN user private' >&2; return 0; fi
    if active conflict; then echo "Secure token is ENABLED for user $name" >&2; fi
    if active mismatch; then echo "Secure token is DISABLED for user other" >&2; return 0; fi
    echo "2026-12-23 12:32:00.123 sysadminctl[124:456] Secure token is DISABLED for user $name" >&2
    if active token_bad; then return 1; fi
}
mock_dscl() {
    [ "$*" = ". -read /Users/$name RecordName UniqueID GeneratedUID PrimaryGroupID NFSHomeDirectory AuthenticationAuthority" ] || return 2
    echo "read=$pass" >&3
    if active missing; then echo private-denied >&2; return 1; fi
    if active wrong_name; then echo 'RecordName: other'; else echo "RecordName: $name"; fi
    if active wrong_uid; then echo 'UniqueID: 502'; else echo 'UniqueID: 501'; fi
    echo 'PrimaryGroupID: 20'
    if active wrong_home; then echo 'NFSHomeDirectory: /var/empty'; else echo "NFSHomeDirectory: /Users/$name"; fi
    if active changed; then echo 'GeneratedUID: ABCDEF12-3456-7890-AAAA-FEDCBA987650'
    else echo 'GeneratedUID: ABCDEF12-3456-7890-AAAA-FEDCBA987654'; fi
    shadow=';ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>'
    mark=';DisabledTags;SecureToken'
    case "$MODE" in
      local_*)
        srp=';ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2,SRP-RFC5054-4096-SHA512-PBKDF2>'
        domain=0F123456789ABCDE0F123456789ABCDE0F123456
        who=$name
        if active local_changed; then domain=1111111111111111111111111111111111111111; fi
        if active local_short; then domain=1234; fi
        if active local_nonhex; then domain=XY123456789ABCDE0F123456789ABCDE0F123456; fi
        if active local_wrong_user; then who=other; fi
        second=$domain
        if active local_different; then second=1111111111111111111111111111111111111111; fi
        kdc=";Kerberosv5;;$who@LKDC:SHA1.$domain;LKDC:SHA1.$second;"
        shadow="$srp $kdc"
        if active local_no_kdc; then shadow=$srp; fi
        if active local_extra; then shadow="$shadow ;OTI;"; fi
        if active local_double; then shadow="$shadow $kdc"; fi
        if active local_present; then shadow="$shadow $mark"; fi
        ;;
    esac
    if active oti; then echo "AuthenticationAuthority: $shadow ;OTI;private"
    elif active token_tag; then echo "AuthenticationAuthority: $shadow ;SecureToken;"
    elif active foreign; then echo "AuthenticationAuthority: $shadow ;UnknownType;"
    elif active no_shadow; then echo "AuthenticationAuthority: $mark"
    elif active duplicate; then echo "AuthenticationAuthority: $shadow $mark $mark"
    elif active present; then echo "AuthenticationAuthority: $shadow $mark"
    elif [ "$written" = yes ]; then printf 'AuthenticationAuthority:\n %s\n %s\n' "$mark" "$shadow"
    else echo "AuthenticationAuthority: $shadow"; fi
}
mock_stat() {
    [ "$*" = '-f %u:%Su /dev/console' ] || return 2
    if active other; then echo '502:other'; else echo "501:$name"; fi
}
mock_sudo() {
    echo attempted >&3
    [ "$pass" = 2 ] && [ "$#" = 7 ] &&
      [ "$*" = "-- mock_dscl . -append /Users/$name AuthenticationAuthority ;DisabledTags;SecureToken" ] || return 2
    echo 'private diagnostics' >&2
    if [ "$MODE" = fail ]; then return 1; fi
    if [ "$MODE" != ignored ]; then written=yes; fi
    echo appended >&3
}
"""


@unittest.skipUnless(SHELL, "requires sh and awk, or Git Bash on Windows")
class Account(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = (ROOT / "scripts/nx729j-account.sh").read_text("ascii")
        for binary in ("id", "launchctl", "sysctl", "fdesetup", "profiles", "sysadminctl", "dscl", "stat", "sudo"):
            source, count = re.subn(r"/(?:usr/)?s?bin/" + binary + r"\b", "mock_" + binary, source)
            if not count:
                raise AssertionError("unexpected command set")
        if set(re.findall(r"/(?:usr/)?s?bin/[\w-]+", source)) - {"/bin/sh", "/usr/bin/awk"}:
            raise AssertionError("unmocked external command")
        source = source.replace("[ -t 0 ] && [ -t 1 ] && [ -t 2 ]", '[ "$MODE" != noninteractive ]')
        cls.mock = MOCKS + source.replace("inspect() {", "inspect() {\n    pass=$((pass+1))")

    def invoke(self, mode, *args, when=1, **extra):
        env = {k: os.environ[k] for k in ("PATH", "SystemRoot", "TEMP", "TMP") if k in os.environ}
        env.update(MODE=mode, WHEN=str(when), **extra)
        # Pass the synthetic program over stdin to avoid Git Bash's command
        # line length limit. Keep LF endings on Windows.
        r = subprocess.run([SHELL, "-s", "--", *args], env=env,
                           capture_output=True, input=self.mock.encode("ascii"), timeout=20)
        self.assertEqual(r.stderr, b"")
        output = r.stdout.decode("ascii")
        for private in ("private", "ABCDEF", "DisabledTags", "ShadowHash", "LKDC", "0F123456"):
            self.assertNotIn(private, output)
        return r.returncode, output.splitlines()

    def test_check_and_repeat_are_read_only(self):
        for args in ((), ("check",)):
            self.assertEqual(self.invoke("ok", *args), (0, ["read=1", "policy=eligible"]))
        self.assertEqual(self.invoke("present", "apply"), (0, ["read=1", "policy=present"]))
        for args in (("apply", "other"), ("other",), ("",)):
            rc, lines = self.invoke("ok", *args)
            self.assertEqual(rc, 2)
            self.assertNotIn("attempted", lines)

    def test_apply_only_after_recheck_and_verify(self):
        rc, lines = self.invoke("ok", "apply")
        self.assertEqual(rc, 0)
        self.assertEqual(lines[2:], ["read=2", "attempted", "appended", "read=3", "policy=verified"])
        rc, lines = self.invoke("present", "apply", when=2)
        self.assertEqual(rc, 0)
        self.assertNotIn("attempted", lines)
        for failure in ("fail", "ignored"):
            rc, lines = self.invoke(failure, "apply")
            self.assertEqual(rc, 1)
            self.assertEqual(lines.count("attempted"), 1)
            self.assertNotIn("policy=verified", lines)
        rc, lines = self.invoke("changed", "apply", when=3)
        self.assertEqual(rc, 1)
        self.assertEqual(lines[-1], "blocked=verification")

    def test_logged_in_local_pair(self):
        self.assertEqual(self.invoke("local_ok"), (0, ["read=1", "policy=eligible"]))
        rc, lines = self.invoke("local_ok", "apply")
        self.assertEqual(rc, 0)
        self.assertEqual(lines[2:], ["read=2", "attempted", "appended", "read=3", "policy=verified"])
        self.assertEqual(self.invoke("local_present", "apply"), (0, ["read=1", "policy=present"]))
        for mode in ("local_short", "local_nonhex", "local_wrong_user", "local_different",
                     "local_no_kdc", "local_extra", "local_double", "local_changed"):
            with self.subTest(mode=mode):
                rc, lines = self.invoke(mode, "apply", when=2)
                self.assertEqual(rc, 1)
                self.assertNotIn("attempted", lines)

    def test_refuse_ambiguous_or_protected_accounts(self):
        for mode in ("root", "service", "real", "unsafe", "noninteractive", "background",
                     "wrong_board", "storage", "encrypted", "fv_bad", "mdm", "mdm_unknown", "dep",
                     "locked", "unknown", "mismatch", "conflict", "token_bad", "missing", "wrong_uid",
                     "wrong_name", "wrong_home", "oti", "token_tag", "foreign", "no_shadow", "duplicate", "other"):
            with self.subTest(mode=mode):
                rc, lines = self.invoke(mode, "apply")
                self.assertEqual(rc, 1)
                self.assertNotIn("attempted", lines)
        for variable in ("SSH_CLIENT", "SSH_CONNECTION", "SSH_TTY", "SUDO_UID", "SUDO_USER"):
            self.assertEqual(self.invoke("ok", "apply", **{variable: "x"}), (1, ["blocked=session"]))

    def test_changed_state_before_write(self):
        for mode in ("other", "changed", "locked", "wrong_uid", "oti", "token_tag", "encrypted", "mdm", "storage"):
            with self.subTest(mode=mode):
                rc, lines = self.invoke(mode, "apply", when=2)
                self.assertEqual(rc, 1)
                self.assertNotIn("attempted", lines)

    def test_ssh_needs_explicit_mode_and_same_console_owner(self):
        ssh = dict(SSH_CLIENT="client", SSH_CONNECTION="remote", SSH_TTY="tty", SIMULATE_SSH="yes")
        self.assertEqual(self.invoke("local_ok", "ssh-check", **ssh), (0, ["read=1", "policy=eligible"]))
        code, output = self.invoke("local_ok", "ssh-apply", **ssh)
        self.assertEqual((code, output[-1]), (0, "policy=verified"))
        for fields in ({}, dict(ssh, SSH_TTY=""), dict(ssh, SIMULATE_SSH=""), dict(ssh, SUDO_UID="501")):
            self.assertEqual(self.invoke("ok", "ssh-apply", **fields), (1, ["blocked=session"]))
        self.assertEqual(self.invoke("ok", "apply", **ssh), (1, ["blocked=session"]))
        self.assertNotIn("attempted", self.invoke("other", "ssh-apply", when=2, **ssh)[1])
