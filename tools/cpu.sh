#!/bin/sh
# CPU of the tracking service over 8 s, in % of one core: whole process, our depth thread, the renderer's threads
export MSYS_NO_PATHCONV=1
adb shell su -c '"
p=\$(pidof com.htc.vr.device.ser)
s() { cat /proc/\$p/stat | sed \"s/.*) //\" | awk \"{print \\\$12+\\\$13}\"; for t in /proc/\$p/task/*; do n=\$(cat \$t/comm); case \$n in xrebp-depth|*Defish*|ft_*|Passthrough*) echo \"\$n \$(sed \"s/.*) //\" \$t/stat | awk \"{print \\\$12+\\\$13}\")\";; esac; done; }
s > /data/local/tmp/a; sleep 8; s > /data/local/tmp/b; paste /data/local/tmp/a /data/local/tmp/b; rm /data/local/tmp/a /data/local/tmp/b"' | awk 'NF==2{printf "process %.0f%%\n",($2-$1)/8} NF>=4{d=($NF-$(NF/2))/8; if(d>0.5) printf "  %s %.0f%%\n",$1,d}'
