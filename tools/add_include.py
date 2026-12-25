import io

p = 'main/ui/list_ui.c'
s = io.open(p, encoding='utf-8', newline='').read()
old = '#include "esp_log.h"'
new = '#include "esp_log.h"\n#include "esp_timer.h"'
assert old in s, 'anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('ok')
