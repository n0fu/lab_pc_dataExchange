import random, subprocess, pathlib
rng = random.Random(1)
src = pathlib.Path('config.ini').read_bytes()
def check(data):
    p = subprocess.run(['./node', '--check'], input=data, stderr=subprocess.PIPE, timeout=3)
    if p.returncode not in (0, 2):
        pathlib.Path('failure.bin').write_bytes(data)
        raise RuntimeError(p.returncode)
    return p.returncode
for size, rc in [(1024,2),(2047,2),(2048,0),(2049,2),(5120,2)]:
    assert check(src.replace(b'size=2048',b'size='+str(size).encode())) == rc
assert check(src+b'\nsize=2048') == 2
valid = 0
for _ in range(500):
    data = bytearray(src)
    for j in range(rng.randint(1,5)):
        i = rng.randrange(len(data))
        op = rng.randrange(3)
        if op == 0: data[i] ^= 1 << rng.randrange(8)
        elif op == 1: del data[i]
        else: data.insert(i,rng.randrange(256))
    valid += check(data)==0
print(f'6 checks passed, mutations=500 accepted={valid} rejected={500-valid} crashes=0')
