# Loupedeck Live プロトコルメモ

出典: <https://github.com/foxxyz/loupedeck> (shallow clone, `HEAD` at time of reading, MIT, 非公式Node.js実装)。
以下の `file:line` は上流リポジトリ内の行番号。**実機未検証**の項目は `VERIFY` と明記する。
実装は `components/loupedeck/ld_proto.c` (純C、ホストgccでテスト可能) と `loupedeck.c`。

## 1. 接続 (USB / CDC-ACM シリアル)

| 項目 | 値 | 出典 |
|---|---|---|
| トランスポート | USBシリアル (OS上は `usbmodem`/`ttyACM`)。ボーレート **256000** | `connections/serial.js:54` |
| VID | Loupedeck `0x2ec2`, Razer `0x1532` | `connections/serial.js:16-19`, `device.js:271,331,356,362` |
| Live PID | `0x0004` (VID 0x2ec2) | `device.js:270-271` |
| Live S PID | `0x0006` | `device.js:330-331` |
| CT / CT v2 | `0x0003` / `0x0007` (本プロジェクト対象外: ディスプレイIDが A/L/R/W) | `device.js:301,319` |
| Razer Stream Controller / X | `0x0d06` / `0x0d09` (VID 0x1532) | `device.js:355-356,361-362` |
| 旧FW (V0.1.X) | WebSocket直結 (`connections/ws.js`)。USB経路とは別。対象外 | `device.js:78-79` |

### ハンドシェイク (疑似WebSocket Upgrade, 生のまま送信、0x82フレーミング無し)

`connections/serial.js:6-12,59-65` — 送信文字列 (改行は **LFのみ**、末尾に空行):

```
GET /index.html\n
HTTP/1.1\n
Connection: Upgrade\n
Upgrade: websocket\n
Sec-WebSocket-Key: 123abc\n
\n
```

最初に受信したチャンクが `HTTP/1.1` で始まれば成功 (`serial.js:13,61`)。それ以外はエラー。
ファームの実装: `loupedeck.c: usb_data_cb` (HANDSHAKE状態で先頭8バイトを比較)。
`VERIFY`: 応答がUSBパケット境界で分割された場合の挙動 (上流も未考慮)。DTR/RTS を立てる必要があるか (上流は node-serialport の open 既定動作に依存、`serial.js:54`)。CDC-ACMのインターフェース番号 (実装は0で open)。

終了時は `0x88 0x80 0 0 0 0` (WSクローズフレーム) を生送信 (`serial.js:14,50`)。本実装では送らない (USB抜去/close任せ)。

## 2. フレーミング

### 送信 (`connections/serial.js:84-103`)

各メッセージの前に WebSocket風ヘッダを付ける (クライアント→デバイスなのでマスクビット立て、マスクキーは 0):

* ペイロード長 `<= 0xff`: `82 (0x80+len) 00 00 00 00` (6バイト) — `serial.js:94-99`
* ペイロード長 `> 0xff`: `82 ff 00 00 00 00 <len:u32BE> 00 00 00 00` (14バイト) — `serial.js:88-92`、テスト `test/connection-serial.test.js:43` で `4000 -> 82 ff 00 00 00 00 00 00 0f a0 00 00 00 00`

**相違/注意**: 上流は `0x80 + len` を1バイトに格納するので `len >= 128` で桁あふれし (`len==127` は `0xff` と衝突)、126〜255バイトのペイロードは壊れる。本実装は `len > 125` から14バイトの長形式を使う (`ld_proto.c: ld_ws_prefix`)。`VERIFY`: デバイスが126〜255バイトに対し長形式を受け付けるか (小さな矩形描画でのみ発生。キー描画=16200B超では常に長形式なので影響なし)。

### 内側パケット (`device.js:238-252`)

```
[len][cmd][tid][data...]
 len = min(3 + data.length, 0xff)   // 先頭バイト自身を含む
 tid = ++transactionID mod 256、0はスキップ (デバイスが無視するため)
```

`len` は0xffで頭打ち。大きいデータ (フレームバッファ) では外側のWS長が正しい長さを持つ。

### 受信 (`parser.js:5-26`, `device.js:200-207`)

ストリームを `0x82` で区切る: `0x82 <L> <L bytes>`。`L` は1バイト (**最大255**; 受信側に長形式の処理は無い)。
`L` バイトのペイロード先頭は内側パケットの `len` (= L)、次に `cmd`, `tid`, `data` (`device.js:201-205`; データは `slice(3, msgLength)`)。
`0x82` 以前のゴミは捨てる (`parser.js:13`)。テスト `test/device-live.test.js:224`: ペイロード `05 00 00 09 00` = len5, cmd 0 (button), tid 0, id 0x09, state 0。
実装: `ld_rx_feed()` (任意チャンク分割に対応)。

トランザクション応答: 送信 `tid` と同じ `tid` を持つ応答が返る (`device.js:204-206`)。上流は `FRAMEBUFF` の応答を待ってから `DRAW` を送る (`test/device-live.test.js:85-87`: 応答 `04 10 01`)。`tid==0` のフレーム (ボタン/タッチ/ティック) は非同期イベント。

## 3. コマンド (`constants.js:52-68`)

| 名前 | 値 | データ |
|---|---|---|
| BUTTON_PRESS | 0x00 | `[id][state]` state 0x00=down, それ以外=up (`device.js:179-184`) |
| KNOB_ROTATE | 0x01 | `[id][int8 delta]` (`device.js:209-213`) |
| SET_COLOR | 0x02 | `[id][r][g][b]` (`device.js:257-263`) 例: `07 02 01 0b ff 00 00` (`test/device-live.test.js:52`) |
| SERIAL | 0x03 | 応答はASCII (trim) (`device.js:51`) |
| RESET | 0x06 | (未使用) |
| VERSION | 0x07 | 応答 `[major][minor][patch]` (`device.js:55`) |
| SET_BRIGHTNESS | 0x09 | `[0..10]` (`device.js:253-256`、`MAX_BRIGHTNESS=10` `constants.js:105`) |
| MCU | 0x0d | (未使用) |
| DRAW | 0x0f | `[display id 2B]` = `00 4d` (`device.js:234-237`; test `05 0f 02 00 4d`) |
| FRAMEBUFF | 0x10 | `[display id 2B][x u16BE][y u16BE][w u16BE][h u16BE][pixels]` (`device.js:117-125`) |
| SET_VIBRATION | 0x1b | `[pattern]` (`device.js:264-266`) |
| TOUCH | 0x4d | 下記 |
| TOUCH_CT | 0x52 | CT用 (Liveでも同じハンドラ `device.js:56`) |
| TOUCH_END | 0x6d | |
| TOUCH_END_CT | 0x72 | |

`device.js:52` の `COMMANDS.TICK` は `constants.js` に存在しない (未定義キー)。ティックは `cmd=0x00 len=4` (`0x04 0x00 0x00 <ts>`) として届き、BUTTON_PRESSハンドラが `buff.length < 2` で無視する (`device.js:180`、`test/device-live.test.js:217-221`)。実装は `ld_decode_button` が `data_len < 2` を弾く。

### ボタン/ノブID (`constants.js:3-30`)

`0x00` knobCT(CTのみ) / `0x01` knobTL / `0x02` knobCL / `0x03` knobBL / `0x04` knobTR / `0x05` knobCR / `0x06` knobBR
`0x07..0x0e` = 丸ボタン 0..7 / `0x0f..0x1a` = CT用ボタン (home, undo, ... e)。
ノブの**押し込み**は BUTTON_PRESS (id 0x01..0x06)、回転は KNOB_ROTATE。

### 触覚 (`constants.js:73-102`)

SHORT 0x01, MEDIUM 0x0a, LONG 0x0f, LOW 0x31, SHORT_LOW 0x32, SHORT_LOWER 0x33, LOWER 0x40, LOWEST 0x41, DESCEND_SLOW/MED/FAST 0x46/0x47/0x48, ASCEND_SLOW/MED/FAST 0x52/0x53/0x58, REV_SLOWEST..FASTEST 0x5e..0x63, RISE_FALL 0x6a, BUZZ 0x70, RUMBLE5..1 0x77..0x7b, VERY_LONG 0x76 (10秒、高周波!)。

### 輝度

`0..10` の整数。上流APIは 0.0〜1.0 を `round(v*10)` に変換 (`device.js:254`)。本実装APIは直接 0..10。

## 4. ディスプレイ

**Live は物理的に480x270の1枚**。上流は3つの論理ディスプレイとして扱い、全て同じ display id `00 4d` ("\x00M") でオフセットを足す (`device.js:276-281`):

| 論理名 | 幅x高 | x オフセット |
|---|---|---|
| left | 60x270 | 0 |
| center | 360x270 | +60 |
| right | 60x270 | +420 |

* キーグリッド: **4列x3行、各90x90**、`x = col*90 (+60 offset)`, `y = row*90`、`index = row*4 + col`、0..11 (`device.js:159-166`, `columns=4 rows=3` `device.js:274,282`)。**スペック(4x3, 90x90, x offset 60)と一致**。
* ピクセルフォーマット: **RGB565 リトルエンディアン** (`device.js:141` コメント, `util.js:35-43` `writeUInt16LE`; `README.md:233`)。赤 = `00 f8` (`test/device-live.test.js:80`)。例外はCTのknobディスプレイのみ big-endian (`device.js:307`)。
* バッファ長 = `w*h*2` を厳密にチェック (`device.js:112-115`)。
* 描画: `FRAMEBUFF` (座標は全体480x270基準の絶対座標 = 論理オフセット加算後) → 応答待ち → `DRAW` (display id) (`device.js:125-128`)。
* 実装は 1 FRAMEBUFF あたり 16200 バイト以下に分割し (`LD_MAX_BAND_BYTES`)、最後に1回だけ `DRAW`。`VERIFY`: 複数のFRAMEBUFF後に1回のDRAWで全部反映されるか (上流は書込みごとにDRAW)。
* **`device.js:44` の `keySize = 90`**。`visibleX = [0, 480]` (`device.js:284`)。

## 5. タッチ (`device.js:214-232`)

`TOUCH(0x4d)`/`TOUCH_CT(0x52)` = 移動、`TOUCH_END(0x6d)`/`TOUCH_END_CT(0x72)` = 終了。
データ: `[?][x:u16BE][y:u16BE][touch id]` — x = `readUInt16BE(1)`, y = `readUInt16BE(3)`, id = `buff[5]` (先頭バイトは未使用/0)。
例 `09 4d 00 00 00 73 00 e2 13` -> x=115, y=226, id=0x13 (`test/device-live.test.js:252`)。
`touchstart` は「そのtouch idを初めて見た時」の合成イベント (`device.js:227`)、`touchend` で削除。複数指対応 (idごと)。
ターゲット判定 (Live, `device.js:286-296`): `x < 60` → left、`x >= 60+360` → right、それ以外 `column = floor((x-60)/90)`, `row = floor(y/90)`, `key = row*4+column`。
実装: `loupedeck.c: key_from_xy`、イベントは `LD_EVT_TOUCH` (`phase`, `touch_id`, `screen`, `key`, `x`, `y`)。
`VERIFY`: touch idは押下ごとに増えていく値 (テストでは 0x13, 0x15, 0x1a, ...)。実装は最大8点を追跡。

## 6. Live S の相違 (`device.js:329-352`)

* PID `0x0006`、`displays` は `center` 1枚のみ: 480x270、オフセット無し、サイドストリップ無し。
* **列5 x 行3 = 15キー**、`visibleX = [15, 465]` → `x = 15 + col*90`、`index = row*5 + col`。可視範囲外のタッチは `{}` (ターゲット無し)。
* ボタン = 4個 (`buttons=[0..3]`)、ノブ = 2個 (`knobCL`, `knobTL`)。
* 実装はデバイス表 (`loupedeck.c: s_devs`) で cols/rows/key_x0 を切替。`CONFIG_MAX_KEY_INDEX=14`。Web UIは4x3固定 (Live優先)。

## 7. 本実装での未確認事項 (VERIFY一覧)

1. CDC-ACMのインターフェース番号と `SET_LINE_CODING(256000)` が必要か / 受け付けられるか。
2. DTR/RTS を立てる必要の有無。
3. ハンドシェイク応答の分割受信。
4. 126〜255バイトペイロードのWSプレフィックス形式。
5. 複数FRAMEBUFF後に単一DRAWでよいか。
6. P4のUSB-OTG (HS/FS) どちらがUSB-Aホストポートに結線されているか。VBUS 5V供給は、手元の実機で給電ハブなしの直結で動くことを確認済み (2026-12-23、確認用PR #68 の版。電圧は未測定)。
7. 受信側の長形式 (`0xff`) は上流が未対応 (デバイスが送らない前提)。
