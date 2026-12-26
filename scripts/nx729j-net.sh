#!/bin/sh
export LC_ALL=C PATH=/usr/bin:/bin:/usr/sbin:/sbin
exec </dev/null
echo 'Local only. Do not share this screen.'
case "${1:-}" in
    ''|init|usb) [ "$#" -le 1 ] || exit 2 ;;
    *) echo 'Usage: sh /var/ngpu/net [init|usb]'; exit 2 ;;
esac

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
    k=$(ssh-keygen -E sha256 -lf /etc/ssh/ssh_host_ed25519_key.pub 2>/dev/null) || return 1
    printf '%s\n' "$k" |
        awk 'NR == 1 && $1 == 256 && $NF == "(ED25519)" && length($2)==50 &&
             $2 ~ /^SHA256:[A-Za-z0-9+\/]+$/ {print $2}'
}
fingerprint=$(host_key)
loopback=no
for addr in $listeners; do
    case "$addr" in all|127.0.0.1) loopback=yes ;; esac
done
if [ -z "$fingerprint" ] && [ "$loopback" = yes ]; then
    if [ "${1:-}" = init ]; then
        ssh-keyscan -4 -T 5 -t ed25519 127.0.0.1 >/dev/null 2>&1
        fingerprint=$(host_key)
    else
        echo 'For first use, run sh /var/ngpu/net init to contact local sshd.'
    fi
fi
printf 'ED25519 %s\n' "${fingerprint:-unavailable}"
if [ "${1:-}" = usb ]; then
    [ -n "$fingerprint" ] && [ "$loopback" = yes ] || exit 1
    echo 'Ctrl-C stops USB.'
    echo "python scripts/nx729j-acm-ssh.py USER --port COMx --fingerprint $fingerprint"
    exec /usr/bin/perl -T -MSocket -MFcntl -e '
    $SIG{PIPE}="IGNORE";
    for $t (12,900) {
        alarm($t==12?120:20);
        -t STDOUT && $<==501 && $>==501 && (stat "/dev/console")[4]==501 or die "Use local account 501\n";
        sysopen D,"/dev/nx729j-acm",O_RDWR|O_NOFOLLOW or die "USB: $!\n";
        -c D && (stat D)[4]==501 && ((stat D)[2]&07777)==0600 or die;
        alarm 15;
        socket S,AF_INET,SOCK_STREAM,0 and connect S,sockaddr_in(22,INADDR_LOOPBACK) or die;
        @f=(\*D,\*S);
        @q=("","");
        SESSION: while(1) {
            $r=$w="";
            for (0,1) {
                if(length $q[$_]) { vec($w,fileno($f[1-$_]),1)=1 }
                else { vec($r,fileno($f[$_]),1)=1 }
            }
            alarm 0 if $t==900;
            select($r,$w,undef,length($w)?5:$t)>0 or die;
            alarm 5 if $t==900;
            for (0,1) {
                ($a,$b)=@f[$_,1-$_];
                if(vec($w,fileno($b),1)) {
                    $n=syswrite($b,$q[$_]);
                    substr($q[$_],0,$n,"") if $n;
                } elsif(vec($r,fileno($a),1)) {
                    $n=sysread($a,$q[$_],1024);
                } else { next }
                die unless defined($n) || $!{ECONNRESET} || $!{EPIPE};
                last SESSION unless $n;
            }
        }
        close S; close D;
    }'
fi
if [ -n "$fingerprint" ] && [ "$loopback" = yes ]; then
    echo 'USB requires a working USBMux device.'
    printf 'python scripts/nx729j-usb-ssh.py USER --fingerprint %s\n' "$fingerprint"
fi
lan=$(ifconfig -a 2>/dev/null | awk '
    /^[^[:space:]]/ { dev = ($1 ~ /^en[0-9]+:$/ ? $1 : "") }
    dev && $1 == "status:" && $2 == "active" { active[dev]=1 }
    dev && $1 == "inet" && $2 ~ /^(10\.|192\.168\.|172\.(1[6-9]|2[0-9]|3[01])\.)/ {
        if (split($2,a,"[.]") != 4) next
        for(i=1;i<=4;i++) if (a[i] !~ /^[0-9]+$/ || a[i]+0>255) next
        ip[dev]=$2
    }
    END { for (d in ip) if (active[d]) print ip[d] }')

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
