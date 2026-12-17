# ldp-agent: Loupedeck PC 常駐エージェント

Loupedeck Live（ESP32-P4 本体）のキーやダイヤルから、ネットワーク上の PC を操作するための常駐プログラムです。
Rust 製で、Windows / macOS / Linux に対応します。仕様は [`docs/PC_AGENT_PROTOCOL.md`](../docs/PC_AGENT_PROTOCOL.md) にあります（Issue #23 / #24 / #25 / #35）。

| crate | 内容 |
|---|---|
| `crates/ldp-protocol` | 通信仕様の実装（エンベロープ、MAC の正規化バイト列、HMAC、リプレイ対策、コマンドの検証、`ui` メッセージ）。I/O・時計・乱数を持たない純粋なライブラリ |
| `crates/ldp-agent` | 常駐エージェント本体（設定、WebSocket サーバー、ペアリング、入力、mDNS、トレイ、自動起動、アップデータ） |

## ビルド

Rust 1.88 以上が必要です。

```sh
cd pc-agent
cargo build --release            # トレイ付き（既定）
cargo build --release --no-default-features   # トレイなし（--headless 専用）
cargo test --workspace
```

Linux でトレイ付きをビルドするには、次のパッケージが必要です（Debian / Ubuntu の例）。

```sh
sudo apt-get install pkg-config libgtk-3-dev libxdo-dev libayatana-appindicator3-dev
```

feature:

| feature | 既定 | 内容 |
|---|---|---|
| `tray` | 有効 | タスクトレイ / メニューバーの UI（`tray-icon` + `tao`） |
| `uinput` | 無効 | Linux uinput バックエンド（**スタブ**。選ぶと `UNSUPPORTED` を返す） |

`unsafe` は `ldp-agent` / `ldp-protocol` では禁止です（`[workspace.lints.rust] unsafe_code = "forbid"`）。唯一の例外は、OS のミュート状態を読む小さな別 crate `ldp-audio`（Windows: Core Audio の COM 呼び出し、macOS: CoreAudio の C 関数）で、`unsafe` はその 2 つのモジュール（`windows.rs` / `macos.rs`）だけに閉じ込め、安全性の根拠をコメントに書いています。`forbid` はモジュール単位では緩められないため、crate を分けています。Linux は `pactl` を呼ぶだけで `unsafe` はありません。

## 使い方

```sh
ldp-agent                  # トレイ常駐（トレイ feature が有効なとき）
ldp-agent --headless --pair   # トレイなし。ペアリングコードを標準出力に表示
ldp-agent --config /path/to/config.toml
ldp-agent autostart enable|disable|status   # ログイン時の自動起動
ldp-agent devices          # ペアリング済みデバイス一覧
ldp-agent unpair <id>      # ペアリング解除（トークンも削除）
ldp-agent update [--apply] # アップデートの確認 / 適用（署名検証あり）
ldp-agent ui set --key 3 --label MUTED --bg '#c00' --image icon.png
ldp-agent config-path
```

### ペアリング

1. エージェントを起動し、トレイメニューの「ペアリングコードを表示」を選ぶ（トレイなしなら `--pair` を付けて起動）。**6 桁のコード**が表示されます（5 分間有効、1 回限り、5 回間違えるとロック）。
2. 本体からエージェントを検出する（mDNS `_ldpagent._tcp`）、またはアドレスを指定して接続する。
3. 本体が `pair` リクエストにコードを入れて送ると、エージェントが 32 バイトのトークンを返します。以後、本体は全メッセージに HMAC-SHA256 を付けます。

未ペアリングの相手は、`pair` 以外のコマンドを一切実行できません。

### 設定ファイル

場所は `ldp-agent config-path` で確認できます（Linux: `~/.config/ldp-agent/config.toml`、macOS: `~/Library/Application Support/ldp-agent/config.toml`、Windows: `%APPDATA%\ldp-agent\config.toml`）。初回起動時に作られます。トークンは**このファイルには書かれません**。

```toml
id = "0123456789abcdef"       # 自動生成。mDNS の id
name = "desk"                  # 表示名（空ならホスト名）
listen = "0.0.0.0:47800"       # 待ち受けアドレス
allow_non_lan = false          # true にすると LAN 外からの接続も受ける（非推奨）

# launch が起動してよいプログラム（完全一致）。http(s):// の URL は常に許可
launch_allowlist = ["firefox", "/usr/bin/code"]

# run が実行してよいコマンド。シェルは使わず program と args を直接起動する
[run.lock]
program = "loginctl"
args = ["lock-session"]

[run.notes]
program = "/usr/bin/gedit"
args = ["/home/me/notes.txt"]

# ペアリング済みデバイス（エージェントが書き込む。手で編集しなくてよい）
[[devices]]
id = "ld-1234"
name = "Loupedeck"
paired_at = 1700000000000
```

### 表示ルール（#35）

PC の状態に応じて、本体のキーやダイヤル横の表示を書き換えます。**`trigger = "mute"` だけ実装済み**で、前面アプリの変化・コマンド出力などのトリガーは未実装です（TODO #35）。

```toml
# ミュート中はキー 3 を赤い背景にして「MUTED」と表示する
[[rules]]
trigger = "mute"
value = "1"                     # 省略時 "1"（= ミュート中）。それ以外の値のときは表示を解除する
target = { kind = "key", id = 3 }   # key: 0-11 (90x90)、knob: 0-5 (60x90)
label = "MUTED"
fg = "#ffffff"
bg = "#cc0000"
image = "/home/me/muted.png"    # 任意。PNG は PC 側で対象サイズに縮小・RGB565 に変換
```

- 本体との接続が切れると、本体が設定どおりの表示に戻します（仕様 §10.6）。
- ミュート状態は `[mute]` で設定します。変化を検知すると `state` を push し、`[[rules]]` を評価して `ui` / `ui_clear` を、接続中のペアリング済み端末へ送ります。端末が後から接続したときは、現在の状態から再評価して送ります。

```toml
[mute]
target = "mic"      # "mic"（既定。既定の録音デバイス）または "speaker"（既定の再生デバイス）
poll_ms = 500       # 監視間隔（100-10000）
```

| OS | 取得方法 | 備考 |
|---|---|---|
| Windows | Core Audio `IAudioEndpointVolume::GetMute`（既定デバイス） | ポーリング |
| macOS | CoreAudio `kAudioDevicePropertyMute`（既定の入力 / 出力デバイス、メイン要素。なければチャンネル 1・2） | ポーリング。ミュート制御を持たないデバイスは「不明」 |
| Linux | `pactl get-source-mute @DEFAULT_SOURCE@`（speaker は `get-sink-mute @DEFAULT_SINK@`） | PulseAudio / PipeWire（pipewire-pulse）。`pactl` がなければ「不明」 |

- 状態が「不明」のときは、直前の値のままにします（何も送りません）。
- `ldp-agent ui set` は、**実行中のエージェント**にローカル IPC で渡し、エージェントが端末ごとのトークンで署名して送ります。IPC は `127.0.0.1` の乱数ポートで待ち受け、起動のたびに作る乱数トークンを `ipc.json`（設定ファイルと同じディレクトリ、Unix は 0600）に保存します。トークンのない・違う要求と、ループバック以外の相手、ブラウザ（`Origin` 付き）の要求は拒否します。エージェントが動いていない・端末が接続していないときはエラーになります。`--dry-run` を付けると、署名済みメッセージを標準出力に表示するだけです（エージェント不要）。
- 画像は 90×90（`--key`）または 60×90（`--knob`）に拡縮・切り抜きして RGB565 にします。透過部分は `--bg` の色で塗ります。

## OS ごとの権限と注意

### macOS

- キー入力の送信には**アクセシビリティ**の許可が必要です。システム設定 → プライバシーとセキュリティ → アクセシビリティ で `ldp-agent` を許可してください。許可がないと `hotkey` / `text` / `media` は `INPUT_FAILED` になります。
- 署名・公証されていないバイナリは、更新のたびに許可が外れることがあります（#25 で別途検討）。

### Windows

- 通常は追加の許可は不要です。管理者権限で動くウィンドウには、一般権限のエージェントからはキーを送れません。
- 初回の待ち受け時に、ファイアウォールの許可（プライベートネットワーク）を求められます。

### Linux

- **X11**: そのまま動作します（`enigo` の x11rb バックエンド）。
- **Wayland**: ほとんどのコンポジタは、一般のクライアントからの疑似キー入力を許しません。XWayland のウィンドウにしか届かない場合があります。確実に使うには uinput が必要です。**uinput バックエンドは未実装（スタブ）** で、`--input uinput` を選ぶと明確なエラーになります。将来は `/dev/uinput` に書き込める権限（`input` グループへの参加と udev ルール）を案内する予定です。
- トレイ表示には `libayatana-appindicator`（GNOME では AppIndicator 拡張）が必要です。ない環境では `--headless` を使ってください。
- トークンの保存には Secret Service（GNOME Keyring / KWallet）を使います。使えない環境では `tokens.json`（権限 0600）に保存し、警告を出します。

## セキュリティモデル

- **認証**: ペアリングで発行した 32 バイトの共有トークンによる、メッセージごとの HMAC-SHA256。MAC の対象は、JSON ではなく固定順・長さ前置の正規化バイト列で、JSON の再シリアライズ差で破られません。
- **リプレイ対策**: `|ts - now| > 30 秒` を拒否し、同じ nonce を 60 秒間は拒否します（MAC 検証後に記録）。
- **LAN 限定**: 接続元が loopback / プライベート / link-local 以外なら接続を受け付けません（`allow_non_lan` で変更可）。
- **未ペアリング拒否**: `pair` 以外は、MAC が検証できない限り実行しません。認証失敗が続く接続は切断します。
- **実行できるものを絞る**: `run` は設定ファイルの ID だけ、`launch` は URL（http/https）か許可リストだけです。任意のコマンドやシェルは実行しません。`hotkey` のキー名は検証し、未知の名前は OS に渡しません。
- **資源制限**: 1 メッセージ 4 KB、1 接続あたり 10 通/秒（バースト 20）、同時接続 16。
- **トークン保管**: OS のキーリング。使えない場合のみ 0600 のファイル。設定ファイルには書きません。
- **v1 の限界**: 通信は暗号化されません（TLS は将来検討）。ペアリングコードも平文で送られるため、ペアリングは信頼できる LAN で行ってください。

## アップデートと署名

`ldp-agent update`（`--apply` で適用）は、次の手順で更新します。**署名検証に失敗したら、実行ファイルには一切触れません。**

1. GitHub Releases のメタデータを取得し、タグが `pc-agent-vX.Y.Z` で、自分の OS・CPU 向けの `ldp-agent-<os>-<arch>[.exe]` と `.minisig` がそろった、現在より新しい最新のリリースを選ぶ（ドラフト・プレリリースは除外）。
2. HTTPS でバイナリと署名ファイルを取得する（HTTP は拒否、サイズ上限あり）。
3. バイナリを、埋め込んだ公開鍵（minisign / ed25519）で検証する。失敗したら更新を拒否する。
4. 検証に成功したときだけ、`self-replace` で実行ファイルを差し替える。

公開鍵は `crates/ldp-agent/src/updater.rs` の `PUBLIC_KEY` です。**現在はプレースホルダ**のままで、この間はどの更新も拒否されます。最初の署名付きリリースの前に、次の手順で本物に置き換えてください。

```sh
minisign -G -p minisign.pub -s minisign.key     # 秘密鍵は CI のシークレットにだけ置く
# minisign.pub の 2 行目（RWQ... で始まる文字列）を PUBLIC_KEY に貼る
minisign -S -s minisign.key -m ldp-agent-linux-x86_64   # -> ldp-agent-linux-x86_64.minisig
```

署名の検証（正しい署名を受理し、改ざん・別の鍵・壊れた署名・プレースホルダを拒否すること、検証に失敗したら Installer が呼ばれないこと）は、`updater.rs` のユニットテストで、テスト時に生成した鍵を使って確認しています。リリースのビルドと署名を行う CI（cargo-dist など）は未実装です。

## CI

`.github/workflows/pc-agent.yml`: ubuntu / macOS / Windows で `cargo fmt --check`、`cargo clippy --all-targets -- -D warnings`、`cargo test`。加えて `cargo audit` と `cargo deny check`（`deny.toml`: MIT と互換のある許諾のみ許可）を実行します。

## MVP で未実装・制限のもの

- ミュート状態の取得は実機で未確認（Windows / macOS は CI でのビルドのみ。CI に音声デバイスがないため）。イベント駆動ではなくポーリング
- Linux の uinput バックエンド（スタブ）、Wayland での入力
- `ui set` の IPC は Windows で `ipc.json` をユーザープロファイル配下の既定 ACL に任せている（Unix のような 0600 の強制はない）
- `mute` 以外のルールのトリガー（#35）
- リリースのビルド・署名の自動化、deb / rpm / Flatpak
- TLS
