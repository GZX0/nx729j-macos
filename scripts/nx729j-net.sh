#!/bin/sh
# Local display only. Do not send this output to the support log.
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
exec </dev/null
echo 'Local only. Do not share this screen.'
case "${1:-}" in
    ''|init) [ "$#" -le 1 ] || exit 2 ;;
    *) echo 'Usage: sh /var/ngpu/net [init]'; exit 2 ;;
esac

# Only active Ethernet-family interfaces on an RFC 1918 LAN. A self-assigned
# address or an "active" en0 alone does not demonstrate network access.
lan=$(ifconfig -a 2>/dev/null | awk '
    /^[^[:space:]]/ { dev = ($1 ~ /^en[0-9]+:$/ ? $1 : "") }
    dev && $1 == "status:" && $2 == "active" { active[dev]=1 }
    dev && $1 == "inet" && $2 ~ /^(10\.|192\.168\.|172\.(1[6-9]|2[0-9]|3[01])\.)/ {
        if (split($2,a,"[.]") != 4) next
        ok=1
        for(i=1;i<=4;i++) if (a[i] !~ /^[0-9]+$/ || a[i]+0>255) ok=0
        if (ok) ip[dev]=$2
    }
    END { for (d in ip) if (active[d]) print ip[d] }')

# launchd can own tcp/22 before the first sshd child is started.
listeners=unknown
if sockets=$(netstat -an -p tcp 2>/dev/null); then
    listeners=$(printf '%s\n' "$sockets" | awk '
        $1 ~ /^tcp(4|46)$/ && $4 ~ /\.22$/ && $NF == "LISTEN" {
            sub(/\.22$/, "", $4)
            if ($4 == "*" || $4 == "0.0.0.0") print "all"
            else if ($4 ~ /^[0-9.]+$/) print $4
        }')
fi
unset sockets
case "$listeners" in
    unknown) echo 'TCP/22 listener unknown' ;;
    '') echo 'TCP/22 no IPv4 listener' ;;
    *) echo 'TCP/22 IPv4 listener present' ;;
esac
host_key() {
    ssh-keygen -E sha256 -lf /etc/ssh/ssh_host_ed25519_key.pub 2>/dev/null |
        awk 'NR == 1 && $1 == 256 && $NF == "(ED25519)" && length($2)==50 &&
             $2 ~ /^SHA256:[A-Za-z0-9+\/]+$/ {print $2}'
}
fingerprint=$(host_key)
loopback=no
for addr in $listeners; do
    case "$addr" in all|127.0.0.1) loopback=yes ;; esac
done
# macOS can generate host keys on the first incoming connection. Only when
# requested, wake an existing loopback listener. Never trust its wire key.
if [ -z "$fingerprint" ] && [ "$loopback" = yes ]; then
    if [ "${1:-}" = init ]; then
        ssh-keyscan -4 -T 5 -t ed25519 127.0.0.1 >/dev/null 2>&1
        fingerprint=$(host_key)
    else
        echo 'For first use, run sh /var/ngpu/net init to contact local sshd.'
    fi
fi
printf 'ED25519 %s\n' "${fingerprint:-unavailable}"
if [ -n "$fingerprint" ] && [ "$loopback" = yes ]; then
    echo 'USB requires a working USBMux device.'
    printf 'python scripts/nx729j-usb-ssh.py USER --fingerprint %s\n' "$fingerprint"
fi
if [ -z "$lan" ]; then
    echo 'LAN IPv4 unavailable. Check Wi-Fi or Ethernet.'
    exit 1
fi
for ip in $lan; do
    listening=no
    for addr in $listeners; do
        case "$addr" in
            all|"$ip") listening=yes; break ;;
            unknown) listening=unknown ;;
        esac
    done
    printf 'LAN %s  TCP/22 bound %s\n' "$ip" "$listening"
    if [ "$listening" = yes ] && [ -n "$fingerprint" ]; then
        echo 'On Windows, replace USER with your local Mac account.'
        printf 'python scripts/nx729j-live.py --connect USER@%s --fingerprint %s\n' "$ip" "$fingerprint"
    fi
done
