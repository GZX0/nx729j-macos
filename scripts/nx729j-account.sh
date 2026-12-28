#!/bin/sh
# SPDX-License-Identifier: MIT
# Manual, single-user adaptation of UniXNU securetoken_disable_job().
# Run as the console user. Remote maintenance requires explicit SSH mode.
# Never read ShadowHashData, prompt for credentials or change a password.
set +x
set +v
set -uf
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
unset CDPATH ENV BASH_ENV SUDO_ASKPASS SUDO_PROMPT

domain=Aqua
case "$#:${1-}" in
    0:|1:check) action=check ;;
    1:apply) action=apply ;;
    1:ssh-check|1:ssh-apply) domain=Background; action=${1#ssh-} ;;
    *) echo 'Usage: sh nx729j-account.sh [check|apply|ssh-check|ssh-apply]'; exit 2 ;;
esac

refuse() { echo "blocked=$1"; exit 1; }
[ -t 0 ] && [ -t 1 ] && [ -t 2 ] || refuse terminal
[ -z "${SUDO_UID-}${SUDO_USER-}" ] || refuse session
if [ "$domain" = Aqua ]; then
    [ -z "${SSH_CLIENT-}${SSH_TTY-}${SSH_CONNECTION-}" ] || refuse session
else
    [ -n "${SSH_CONNECTION-}" ] && [ -n "${SSH_CLIENT-}" ] && [ -n "${SSH_TTY-}" ] || refuse session
fi

inspect() {
    uid=$(/usr/bin/id -u 2>/dev/null) || refuse identity
    user=$(/usr/bin/id -un 2>/dev/null) || refuse identity
    case "$uid" in ''|0*|*[!0-9]*) refuse identity ;; esac
    case "$user" in ''|[!a-zA-Z]*|*[!a-zA-Z0-9_.-]*|root|daemon|nobody|Guest) refuse identity ;; esac
    [ "$uid" -ge 501 ] 2>/dev/null && [ "$uid" -lt 60000 ] || refuse identity
    real=$(/usr/bin/id -ur 2>/dev/null) && [ "$real" = "$uid" ] || refuse identity
    session=$(/bin/launchctl managername 2>/dev/null) && [ "$session" = "$domain" ] || refuse session
    board=$(/usr/sbin/sysctl -n kern.rm8 2>/dev/null) || refuse board
    printf '%s\n' "$board" | /usr/bin/awk 'NR==1 {ok=($0 ~ /^NX729J data writes=[0-9]+ errors=0 read_errors=0$/)} END {exit !ok}' ||
        refuse board
    fv=$(/usr/bin/fdesetup status 2>&1) && [ "$fv" = 'FileVault is Off.' ] || refuse filevault
    managed=$(/usr/bin/profiles status -type enrollment 2>&1) &&
        [ "$managed" = 'Enrolled via DEP: No
MDM enrollment: No' ] || refuse management
    token=$(/usr/sbin/sysadminctl -secureTokenStatus "$user" 2>&1) || refuse token
    printf '%s\n' "$token" | /usr/bin/awk -v who="$user" '
        {sub(/^[0-9-]+ [0-9:.+-]+ sysadminctl\[[0-9]+:[0-9a-fA-Fx]+\] /,"")}
        END {exit !(NR==1 && $0=="Secure token is DISABLED for user " who)}' || refuse token

    # Accept the seed or its observed post-login SRP and local KDC pair.
    # Check both realm copies literally and keep the identity stable across
    # checks. Never print the realm, UID, account name or authority list.
    record=$(/usr/bin/dscl . -read "/Users/$user" RecordName UniqueID GeneratedUID PrimaryGroupID \
        NFSHomeDirectory AuthenticationAuthority 2>/dev/null) || refuse local_record
    summary=$(printf '%s\n' "$record" | /usr/bin/awk -v who="$user" -v uid="$uid" '
        function auth(v, prefix, hex) {
            if (v==";ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>") ++seed
            else if (v==";ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2,SRP-RFC5054-4096-SHA512-PBKDF2>") ++srp
            else if (v==";DisabledTags;SecureToken") ++marker
            else {
                prefix=";Kerberosv5;;" who "@LKDC:SHA1."
                hex=substr(v,length(prefix)+1,40)
                if (length(hex)!=40 || hex~/[^0-9A-Fa-f]/ ||
                    v!=prefix hex ";LKDC:SHA1." hex ";") bad=1
                else {++lkdc; realm=hex}
            }
        }
        $1=="AuthenticationAuthority:" {++aa; more=1; for(i=2;i<=NF;++i) auth($i); next}
        more && /^[ \t]+;/ {for(i=1;i<=NF;++i) auth($i); next}
        {more=0}
        $0=="RecordName: " who {++name; next}
        $0=="UniqueID: " uid {++id; next}
        $0=="PrimaryGroupID: 20" {++staff; next}
        $0=="NFSHomeDirectory: /Users/" who {++home; next}
        $1=="GeneratedUID:" && NF==2 {
            guid=$2; ++uuid
            if (split(guid,g,"-")!=5 || length(g[1])!=8 || length(g[2])!=4 ||
                length(g[3])!=4 || length(g[4])!=4 || length(g[5])!=12 ||
                guid~/[^A-Fa-f0-9-]/ || guid!~/[1-9a-fA-F]/) bad=1
            next
        }
        {bad=1}
        END {
            if (bad || name!=1 || id!=1 || staff!=1 || home!=1 || uuid!=1 ||
                aa!=1 || seed+srp!=1 || srp!=lkdc || marker>1) exit 1
            print guid "/" realm, (marker ? "present" : "eligible")
        }') || refuse local_record
    unset record token
    identity="$uid/$user/${summary%% *}"
    state=${summary#* }
    owner=$(/usr/bin/stat -f '%u:%Su' /dev/console 2>/dev/null) &&
        [ "$owner" = "$uid:$user" ] || refuse console
}

inspect
if [ "$action" = check ] || [ "$state" = present ]; then
    echo "policy=$state"
    exit 0
fi
echo 'This policy affects future Secure Token and FileVault setup for your account.'
original=$identity
inspect
[ "$identity" = "$original" ] || refuse account_changed
if [ "$state" = present ]; then echo 'policy=present'; exit 0; fi
[ "$state" = eligible ] || refuse local_record
/usr/bin/sudo -- /usr/bin/dscl . -append "/Users/$user" AuthenticationAuthority ';DisabledTags;SecureToken' \
    </dev/null >/dev/null 2>/dev/null || refuse update
inspect
[ "$identity" = "$original" ] && [ "$state" = present ] || refuse verification
echo 'policy=verified'
