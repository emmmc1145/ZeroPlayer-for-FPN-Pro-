import io

p = 'main/main.c'
s = io.open(p, encoding='utf-8', newline='').read()
s = s.replace('#define LIST_SELFTEST 0', '#define LIST_SELFTEST 1', 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('list selftest on')
