"""Verify all three local reports for each block size, including incomplete runs."""
import csv
import sys
from pathlib import Path


def verify(folder, count):
    rows = []
    for k in (2,):
        case = folder / str(k)
        for node in range(3):
            tag = f'm{node}'
            name, *fields = (case / f'report-{tag}.txt').read_text().split()
            report = dict(field.split('=', 1) for field in fields)
            with (case / f'hist-{tag}.csv').open() as f:
                bins = [(int(r['us_floor']), int(r['count'])) for r in csv.DictReader(f)]
            complete, late, lost = (int(report[key]) for key in ('complete', 'late', 'lost'))
            if not (name == tag and int(report['bytes']) == k * 1024
                    and int(report['window_us']) == 200 and int(report['cycles']) == count
                    and complete + lost == count and 0 <= late <= complete <= count
                    and sum(n for _, n in bins) == complete
                    and sum(n for t, n in bins if t > 200) <= late
                    <= sum(n for t, n in bins if t >= 200)):
                raise ValueError(f'Inconsistent data: {case}/{tag}')
            rows.append([k, node, count, complete - late, late, lost,
                         report.get('median',''), report.get('p99',''), report.get('max','')])
    with (folder / 'summary.csv').open('w', newline='') as f:
        writer = csv.writer(f)
        writer.writerow(['KiB','node','cycles','within_200','late','lost','median_us','p99_us','max_us'])
        writer.writerows(rows)
    for k in (2,):
        group = [r for r in rows if r[0] == k]
        print(f'{k} KiB: on time (0/1/2) ' + ' / '.join(str(r[3]) for r in group) + f' of {count}')
    return 3 if any(r[5] for r in rows) else 4 if any(r[4] for r in rows) else 0


if __name__ == '__main__':
    sys.exit(verify(Path(sys.argv[1]), int(sys.argv[2])))
