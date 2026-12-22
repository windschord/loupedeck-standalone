# 実機確認用テストスクリプト: キー・ノブ・下部ボタンの入力を表示とログに出す
var BG = '#303030'
var touch = [0,0,0,0,0,0,0,0,0,0,0,0]
var knob = {1:0, 2:0, 3:0, 4:0, 5:0, 6:0}

# キーはキーとしてのみ動かす (ノブとは連動しない)。保存済み config.json の古い表示を上書きする
for i: 0..11 ld.label(i, 'K' + str(i)) ld.bg(i, BG) end

def on_knob(id, delta)
  knob[id] += delta
  var cw = delta > 0
  var dir = cw ? 'CW' : 'CCW'
  var amount = delta < 0 ? -delta : delta
  print('knob ' + str(id) + ' dir=' + dir + ' amount=' + str(amount) + ' total=' + str(knob[id]))
  ld.knob_label(id, dir + ' ' + (cw ? '+' : '-') + str(amount), {'bg': cw ? '#206020' : '#602020'})
  ld.knob_value(id, knob[id], -50, 50)
end

def on_knob_press(id, pressed)
  print('knob ' + str(id) + ' click ' + (pressed ? 'down' : 'up'))
  if pressed
    knob[id] = 0
    ld.knob_label(id, 'CLICK', {'bg': '#806000'})
  else
    ld.knob_label(id, 'N' + str(id), {'bg': '#000060'})
  end
  ld.knob_value(id, knob[id], -50, 50)
end

def on_button(id, pressed)
  # the round buttons are page selectors: their LEDs follow the page colours, so only log here
  print('button ' + str(id) + (pressed ? ' down' : ' up'))
end

def on_touch(key, kind)
  if kind == 'move' return end
  print('touch key=' + str(key) + ' ' + kind)
  if key < 0 return end
  if kind == 'start'
    touch[key] += 1
    ld.bg(key, '#008000')
    ld.label(key, 'K' + str(key) + ' x' + str(touch[key]))
  elif kind == 'end'
    ld.bg(key, BG)
  end
end

def on_page(name, index)
  print('page ' + name + ' index=' + str(index))
end

for id: 1..6 ld.knob_label(id, 'N' + str(id), {'bg': '#000060'}) ld.knob_value(id, 0, -50, 50) end
print('test script loaded')
ld.redraw()
