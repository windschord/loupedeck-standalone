# 実機確認用テストスクリプト: キー・ノブ・下部ボタンの入力を表示とログに出す
var BG = '#303030'
var touch = [0,0,0,0,0,0,0,0,0,0,0,0]
var knob = {1:0, 2:0, 3:0, 4:0, 5:0, 6:0}
# ノブの位置に近いキー: 左列 TL/CL/BL = キー 0/4/8、右列 TR/CR/BR = キー 3/7/11
var knob_key = {1:0, 2:4, 3:8, 4:3, 5:7, 6:11}
var btn_cnt = [0,0,0,0,0,0,0,0]
var COLORS = ['#FF0000','#00FF00','#0000FF','#FFFF00','#FF00FF','#00FFFF','#FFFFFF','#FF8000']

def show_knob(id, pressed)
  var k = knob_key[id]
  ld.label(k, 'N' + str(id) + ' ' + str(knob[id]))
  ld.bg(k, pressed ? '#806000' : '#000060')
end

def on_knob(id, delta)
  knob[id] += delta
  print('knob ' + str(id) + ' delta=' + str(delta) + ' value=' + str(knob[id]))
  ld.knob_value(id, knob[id], -50, 50)
  show_knob(id, false)
end

def on_knob_press(id, pressed)
  print('knob_press ' + str(id) + (pressed ? ' down' : ' up'))
  if pressed knob[id] = 0 end
  if pressed
    ld.knob_label(id, 'N' + str(id) + ' PUSH', {'bg': '#806000'})
  else
    ld.knob_label(id, nil, {'bg': '#000060'})
  end
  ld.knob_value(id, knob[id], -50, 50)
  show_knob(id, pressed)
end

def on_button(id, pressed)
  print('button ' + str(id) + (pressed ? ' down' : ' up'))
  if pressed
    btn_cnt[id] += 1
    ld.button_color(id, COLORS[(id + btn_cnt[id]) % 8])
  end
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
    var is_knob = false
    for id: knob_key.keys() if knob_key[id] == key is_knob = true end end
    ld.bg(key, is_knob ? '#000060' : BG)
  end
end

def on_page(name, index)
  print('page ' + name + ' index=' + str(index))
end

for id: 1..6 show_knob(id, false) ld.knob_value(id, 0, -50, 50) end
print('test script loaded')
ld.redraw()
