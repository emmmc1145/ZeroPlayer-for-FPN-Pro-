import io

# 1) 关掉列表自测钩子
p = 'main/main.c'
s = io.open(p, encoding='utf-8', newline='').read()
s = s.replace('#define LIST_SELFTEST 1', '#define LIST_SELFTEST 0', 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)

# 2) 去掉填字里的临时诊断日志（重写后已无 set_text 计时，确认一下）
p2 = 'main/ui/list_ui.c'
s2 = io.open(p2, encoding='utf-8', newline='').read()
print('临时日志残留:', s2.count('[填字]'))
print('LIST_SELFTEST 0 设置完成')
