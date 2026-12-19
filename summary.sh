#!/bin/bash
set -eu
cd "$1/2"
echo 'KiB,node,cycles,within_200,late,lost,median_us,p99_us,max_us' > ../summary.csv
for m in 0 1 2; do
  awk -v id="$m" -v n="$2" '
    NR==1 {for(i=2;i<=NF;i++){split($i,p,"="); a[p[1]]=p[2]} ;next}
    FNR>1 {split($0,b,","); total+=b[2];if(b[1]>200)low+=b[2];if(b[1]>=200)high+=b[2]}
    END {if(a["bytes"]!=2048 || a["cycles"]!=n || a["window_us"]!=200 ||
            total!=a["complete"] || total+a["lost"]!=n ||
            a["late"]+0<low || a["late"]+0>high)exit 2
         OFS=",";print 2,id,n,total-a["late"],a["late"],a["lost"],a["median"],a["p99"],a["max"]}
  ' "report-m$m.txt" "hist-m$m.csv" >> ../summary.csv
done
cat ../summary.csv
