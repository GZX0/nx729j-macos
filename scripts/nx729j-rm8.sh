#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual, local status only. No password prompts, input files or saved logs.
export LC_ALL=C
exec </dev/null
/usr/sbin/sysctl kern.rm8 2>/dev/null || echo 'board=unavailable'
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
# Count only fixed signatures. The window can contain unrelated attempts,
# redaction and missing events. Never print the original text or identifiers.
{
    /usr/bin/log show --style compact --info --last 10m --predicate \
        'process == "opendirectoryd" OR process == "passwd" OR process == "sysadminctl" OR process == "accountsd"' 2>/dev/null
    printf '\nrm8-status=%s\n' "$?"
} | /usr/bin/awk '
{
    last = $0
    msg = tolower($0)
    if (msg ~ /password change allowed/) allow++
    if (msg ~ /password change (denied|not allowed|rejected)|oderrorcredentialspassword(quality|too|needs)/) reject++
    if (msg ~ /adding first sep credential/) first++
    if (msg ~ /failed creating new aks verifier/) {
        verifier++
        if (msg ~ /(^|[^0-9a-f])(0x)?e00002c7([^0-9a-f]|$)/) unsupported++
    }
    if (msg ~ /failed to add\/update sep credential/) sep++
    if (msg ~ /apfsvolumesetunlockrecord/) {
        seq = msg ~ /eilseq|(err(or|no)?|code|returned)[ :=(]+92([^0-9]|$)/
        if (seq) invalid++
        if (seq || msg ~ /fail|error [1-9]/) unlock++
    }
    if (msg ~ /odrecordchangepassword failed|oderrorcredentialsoperationfailed/) od++
}
END {
    if (last != "rm8-status=0") {
        print "logs=unavailable"
        exit 1
    }
    printf "logs=10m policy_allow=%d policy_reject=%d od_fail=%d\n", allow, reject, od
    printf "first_sep=%d sep_fail=%d verifier_fail=%d unsupported=%d\n", first, sep, verifier, unsupported
    printf "unlock_fail=%d unlock_eilseq=%d\n", unlock, invalid
}'
