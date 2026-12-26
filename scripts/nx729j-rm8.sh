#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual, local status only. No password prompts, input files or saved logs.
export LC_ALL=C
exec </dev/null
/usr/sbin/sysctl kern.rm8 2>/dev/null || echo 'board=unavailable'
window=10m
if [ "$1" = 2 ]; then window=2m; fi
# Count only fixed signatures. The window can contain unrelated attempts,
# redaction and missing events. Never print the original text or identifiers.
{
    /usr/bin/log show --style compact --info --last "$window" --predicate \
        'process == "opendirectoryd" OR process == "passwd" OR process == "sysadminctl" OR process == "accountsd"' 2>/dev/null
    printf '\nrm8-status=%s\n' "$?"
} | /usr/bin/awk -v window="$window" '
{
    last = $0
    msg = tolower($0)
    if (msg ~ /password change allowed/) allow++
    if (msg ~ /password change (denied|not allowed|rejected)|oderrorcredentialspassword(quality|too|needs)/) reject++
    if (msg ~ /adding first sep credential/) first++
    if (msg ~ /failed creating new aks verifier/) {
        verifier++
        code = msg
        sub(/^.*failed creating new aks verifier/, "", code)
        if (code ~ /[:=][[:space:]]*((0x)?e00002c7|3758097095|-536870201)[[:space:]]*$/) unsupported++
        else if (code ~ /[:=][[:space:]]*((0x)?e00002d8|3758097112|-536870184)[[:space:]]*$/) notready++
        else if (code ~ /[:=][[:space:]]*(0x)?e00002(c1|e2)[[:space:]]*$/) permission++
        else unknown++
    }
    if (msg ~ /failed to add\/update sep credential/) sep++
    if (msg ~ /apfsvolumesetunlockrecord/) {
        seq = msg ~ /eilseq|(err(or|no)?|code|returned)[ :=(]+92([^0-9]|$)/
        if (seq) invalid++
        if (seq || msg ~ /fail|error [1-9]/) unlock++
    }
    if (msg ~ /odrecordchangepassword/) change++
    if (msg ~ /odrecordchangepassword failed/) changefail++
    if (msg ~ /odrecordverifypassword/) verify++
    if (msg ~ /odrecordverifypassword(withoptions)? failed/) verifyfail++
    if (msg ~ /oderrorcredentialsoperationfailed/) generic++
}
END {
    if (last != "rm8-status=0") {
        print "logs=unavailable"
        exit 1
    }
    printf "logs=%s policy_allow=%d policy_reject=%d generic_fail=%d\n", window, allow, reject, generic
    printf "change=%d change_fail=%d verify=%d verify_fail=%d\n", change, changefail, verify, verifyfail
    printf "first_sep=%d sep_fail=%d verifier_fail=%d\n", first, sep, verifier
    printf "unsupported=%d not_ready=%d permission=%d unknown=%d\n", unsupported, notready, permission, unknown
    printf "unlock_fail=%d unlock_eilseq=%d\n", unlock, invalid
}'
rc=$?
# Keep this query out of the log window just collected.
token=unknown
if name=$(/usr/bin/id -un 2>/dev/null); then
    case "$name" in
        ''|-*|root) ;;
        *)
            if status=$(/usr/sbin/sysadminctl -secureTokenStatus "$name" 2>&1); then
                case "$status" in
                    *"Secure token is DISABLED for user "*) token=disabled ;;
                    *"Secure token is ENABLED for user "*) token=enabled ;;
                esac
            fi ;;
    esac
fi
unset name status
echo "token=$token"
exit "$rc"
