package spec

// 出典は README.md / docs/PROTOCOL.md / docs/TESTING.md。ストーリーは README の機能説明から起こした案（status: draft）。
// 推測で埋めない方針: 日付(decided_at)・確認記録(last_verified/verified_by)は書かない。

stories: [
	{id: "US-001", as_a: "Loupedeck Live の所有者", i_want: "PC やデスクトップソフトなしで Loupedeck Live を単独で使いたい", so_that: "常時起動の LAN 機器として設置できる", status: "draft"},
	{id: "US-002", as_a: "Loupedeck Live の所有者", i_want: "キー・ノブ・ボタンの操作で HTTP / MQTT / Wake-on-LAN の動作を起こしたい", so_that: "家庭内の機器を物理操作で制御できる", status: "draft"},
	{id: "US-003", as_a: "Loupedeck Live の所有者", i_want: "Web UI から設定とキー表示を編集したい", so_that: "ファームウェアを書き換えずに構成を変えられる", status: "draft"},
	{id: "US-004", as_a: "Loupedeck Live の所有者", i_want: "キーのラベル・アイコン・背景色（日本語を含む）を好みに合わせて表示したい", so_that: "各キーの役割をひと目で判別できる", status: "draft"},
	{id: "US-005", as_a: "上級ユーザー", i_want: "組み込みスクリプトで操作や HTTP 結果に応じた処理とキー表示更新を書きたい", so_that: "設定だけでは表せない動作を実現できる", status: "draft"},
	{id: "US-006", as_a: "Loupedeck Live の所有者", i_want: "誤った設定やスクリプトの暴走があっても機器が使い続けられ、設定を失いたくない", so_that: "設置後に手を触れず安定して運用できる", status: "draft"},
	{id: "US-007", as_a: "LAN 管理者", i_want: "LAN 内の他サイトの悪意あるページや過大な入力から機器を守りたい", so_that: "意図しない操作や停止を受けない", status: "draft"},
	{id: "US-008", as_a: "開発者", i_want: "ビルド・ホストテストの品質基準を CI で維持したい", so_that: "実機を使わずに回帰を検出できる", status: "draft"},
	{id: "US-009", as_a: "Spotify を聴く Loupedeck Live の所有者", i_want: "ノブとキーで、ジャケットを見ながらプレイリストと曲を選んで再生したい", so_that: "スマホや PC の画面を開かずに、手元で聴きたいものを流せる", status: "draft"},
]

requirements: [
	{
		id:        "REQ-0001"
		title:     "Loupedeck Live の USB 接続"
		statement: "Loupedeck Live を USB ホストポートに接続した時、システムは CDC-ACM 接続とハンドシェイクを行い、接続状態を GET /api/state で報告しなければならない"
		type:      "functional"
		status:    "active"
		priority:  "must"
		stories:   ["US-001"]
		rationale: {
			why:    "PC を介さずに Loupedeck Live を扱うことが本プロジェクトの目的のため"
			source: "README.md 冒頭・ハードウェア節、docs/PROTOCOL.md 1章"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する"
			method: "device"
		}]
	},
	{
		id:         "REQ-0002"
		title:      "フレーミングとイベント解釈"
		statement:  "システムは Loupedeck の 0x82 フレームを任意のチャンク分割で再構成し、ボタン・ノブ・タッチのイベントに変換しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-001", "US-002"]
		depends_on: ["REQ-0001"]
		rationale: {
			why:    "キー操作をアクションへ結び付ける前提として、入力イベントを正しく解釈する必要があるため"
			source: "docs/PROTOCOL.md 2〜3章、docs/TESTING.md 2章"
		}
		verification: [
			{kind: "test", ref: "components/loupedeck/test/test_proto.c::ld_rx_feed / ld_pkt_parse"},
		]
	},
	{
		id:         "REQ-0003"
		title:      "USB 切断後の自動再接続"
		statement:  "USB の切断・CDC_ACM_HOST_ERROR・ack の連続失敗が起きた時、システムは接続を閉じて自動的に再接続しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "should"
		stories:    ["US-001", "US-006"]
		depends_on: ["REQ-0001"]
		rationale: {
			why:    "設置後に手動で再起動しなくても使い続けられるようにするため"
			source: "README.md ステータス節（堅牢化の実機未検証項目）、components/loupedeck/loupedeck.c"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する"
			method: "device"
		}]
	},
	{
		id:         "REQ-0004"
		title:      "操作に応じたアクション実行"
		statement:  "キーのタップ・ノブの回転と押し込み・丸ボタンの押下を検出した時、システムは設定されたアクション（http / mqtt / wol / page / script）を実行しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-002"]
		depends_on: ["REQ-0002", "REQ-0005"]
		rationale: {
			why:    "操作を HTTP・MQTT・WoL 等へ変換することが製品の中核機能のため"
			source: "README.md 冒頭・設定節"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する"
			method: "device"
		}]
	},
	{
		id:        "REQ-0005"
		title:     "設定の検証"
		statement: "システムは config.json を保存または読込する前に、brightness 0..10・キー index 0..14（機種によらず同じ範囲で検証する。Live が使うのは 0..11、Live S は 0..14）・ボタン index 0..7・ページ数16以下・ラベル47バイト以下・重複 index なしを検証し、不正なら保存せず理由を返さなければならない"
		type:      "functional"
		status:    "active"
		priority:  "must"
		stories:   ["US-003", "US-006"]
		rationale: {
			why:    "不正な設定が実行時の誤動作や保存データの破損を起こさないようにするため"
			source: "README.md 設定節・REST API 節、docs/TESTING.md 6章"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_config.c::config_validate"},
		]
	},
	{
		id:         "REQ-0006"
		title:      "壊れた設定の控え"
		statement:  "保存された設定が壊れている時（JSON として読めない、大きすぎる、形式の番号が正しくない、REQ-0038 の変換ができない、または変換の後でも検証を通らない。新しすぎる形式は REQ-0051）、システムは config.json を同じフォルダの config.json.bad に写し、config.json は変えずに、初期設定を RAM 上だけで使って起動し、storage.config_recovered で報告しなければならない。config.json を置き換えるのは、利用者が保存・復元・初期化をした時だけとする。写せなかった時と、読み取りエラーで中身が分からない時は、storage.config_invalid_kept で報告しなければならない（Web UI からの保存時に写すのを再試行し、それでも失敗したら警告のうえ上書きしてよい。前の保存が途中で切れ、完全な設定が config.json.tmp にしかない時は、上書きせず保存を断る）"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-006"]
		depends_on: ["REQ-0005"]
		rationale: {
			why:    "設定は利用者が作ったものなので、壊れて読めなくなっても、本体の判断で消してはならない。壊れたと判断した原因がファイルでなく本体の側にあることもあるので、直して元に戻せる形で残し、置き換えるのは利用者が決めた時だけにする。設定が使えない間も本体は起動し、何が起きたかを知って直せるようにする。控えを残せない時の保存は、利用者に警告したうえで認める"
			source: "バックアップなしの上書きで利用者の設定が失われた不具合、2026-12-22 の所有者の決定（控えを残せない時も、警告したうえで保存は認める）、2026-12-24 の所有者の決定（壊れている時は控えを残して初期設定で起動する）"
			decided_at: "2026-12-24"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_rejected"},
			{kind: "manual", ref: "実機で config.json を壊して起動し、config.json.bad に写ること、config.json が変わらないことと、/api/state の storage を確認する", method: "device"},
		]
	},
	{
		id:        "REQ-0007"
		title:     "LittleFS マウント失敗時の非破壊動作"
		statement: "LittleFS のマウントに失敗した時、システムは自動フォーマットせず1回再試行し、なお失敗なら初期設定を RAM 上だけで使って起動を続けなければならない（パーティション先頭の2消去ブロックがすべて 0xFF の初回起動だけは自動フォーマットする。LittleFS の管理情報はこの2ブロックにある）"
		type:      "functional"
		status:    "superseded"
		priority:  "must"
		stories:   ["US-006"]
		rationale: {
			why:    "一時的なマウント失敗で設定・アイコン・スクリプトが全消去されることを避けるため"
			source: "README.md 「保存先と config.json の保護」節"
			retired_why: "保存先を SD カードに変え、カードをマウントできない時は起動しないことにしたため（2026-12-22 の所有者の決定）"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機でマウント失敗を再現し、storage.degraded と非フォーマットを確認する"
			method: "device"
		}]
	},
	{
		id:        "REQ-0008"
		title:     "ネットワーク接続と Web UI 到達"
		statement: "システムは Ethernet で DHCP により IP を取得し、mDNS ホスト名 loupedeck-standalone.local で Web UI を提供しなければならない"
		type:      "functional"
		status:    "active"
		priority:  "must"
		stories:   ["US-001", "US-003"]
		rationale: {
			why:    "利用者が LAN 上のブラウザから設定できるようにするため"
			source: "README.md 構成節・ビルド節"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する"
			method: "device"
		}]
	},
	{
		id:         "REQ-0009"
		title:      "REST API による設定・状態の操作"
		statement:  "システムは REST API（/api/config, /api/config/history, /api/crashes, /api/state, /api/icons, /api/fonts, /api/scripts, /api/actions/test, /api/press, /api/storage/format）を提供し、設定保存後に画面を再描画しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-003"]
		depends_on: ["REQ-0005"]
		rationale: {
			why:    "Web UI と外部ツールが同じ手段で設定を編集できるようにするため"
			source: "README.md REST API 節"
		}
		verification: [{
			kind:   "manual"
			ref:    "実機で curl により各エンドポイントの応答を確認する"
			method: "device"
		}]
	},
	{
		id:         "REQ-0010"
		title:      "状態変更リクエストの CSRF 対策"
		statement:  "POST / PUT / DELETE を受けた時、システムは X-LD-Request: 1 ヘッダが無い場合、および Origin が Host と一致しない場合（Origin: null を含む）に 403 を返さなければならない"
		type:       "quality"
		status:     "active"
		priority:   "must"
		stories:    ["US-007"]
		depends_on: ["REQ-0009"]
		rationale: {
			why:    "認証がなくても LAN 内の他サイトのページから操作されることを防ぐため"
			source: "README.md 「状態変更リクエストの CSRF 対策」節"
		}
		verification: [
			{kind: "test", ref: "components/webui/test/test_webui_util.c::test_csrf"},
		]
	},
	{
		id:        "REQ-0011"
		title:     "リクエストサイズ・時間の制限"
		statement: "JSON ボディの括弧ネストが16段を超えた時、システムは 400 を返さなければならない。ボディ受信が無通信10秒を3回連続、または全体30秒（フォントは120秒）を超えた時は 408 を返して接続を閉じなければならない"
		type:      "quality"
		status:    "active"
		priority:  "must"
		stories:   ["US-007", "US-006"]
		rationale: {
			why:    "過大・低速な入力で単一ワーカーの httpd が占有・スタック枯渇しないようにするため"
			source: "README.md 「リクエストの制限」節"
		}
		measures: [{subject: "webui.json.nest_depth", op: "<=", value: 16, unit: "段"}]
		verification: [
			{kind: "test", ref: "components/config/test/test_config.c::config_json_parse_limited"},
			{kind: "test", ref: "components/webui/test/test_webui_util.c::test_read"},
		]
	},
	{
		id:        "REQ-0012"
		title:     "キー画像の描画と差分更新"
		statement: "システムは背景色・アイコン・ラベルから 90x90 RGB565 のキー画像を合成して表示し、変化したキーだけを再描画しなければならない"
		type:      "functional"
		status:    "active"
		priority:  "must"
		stories:   ["US-004"]
		rationale: {
			why:    "キーの役割を表示で判別できるようにし、USB 転送量を抑えるため"
			source: "README.md 「ラベル描画と日本語フォント」節"
		}
		verification: [{
			kind:       "acceptance"
			ref:        "実機で設定したラベル・アイコン・背景色のキー表示を目視する"
			observable: "Loupedeck のキー画面に設定した背景色・アイコン・ラベルが表示される"
			method:     "device"
		}]
	},
	{
		id:        "REQ-0013"
		title:     "ラベル用 TTF フォントの受付と検証"
		statement: "システムは TrueType（glyf+loca）の .ttf（1KB〜3MB）だけを受け付け、構造が不正なフォントと OpenType-CFF を拒否しなければならない"
		type:      "functional"
		status:    "active"
		priority:  "should"
		stories:   ["US-004"]
		rationale: {
			why:    "日本語ラベルを表示可能にしつつ、壊れたフォントで描画が破綻しないようにするため"
			source: "README.md フォント節、docs/TESTING.md 2章"
		}
		verification: [
			{kind: "test", ref: "components/render/test/test_ttf_check.c::render_ttf_check"},
		]
	},
	{
		id:        "REQ-0014"
		title:     "Berry スクリプトの実行"
		statement: "システムは SD カードの loupedeck/scripts/main.be を専用タスクで実行し、on_button / on_knob / on_touch / on_tick 等のハンドラと ld / net モジュールを提供しなければならない"
		type:      "functional"
		status:    "active"
		priority:  "should"
		stories:   ["US-005"]
		rationale: {
			why:    "設定だけでは表せない動的な処理を利用者が書けるようにするため"
			source: "README.md スクリプト節"
		}
		verification: [
			{kind: "test", ref: "components/script/test/host_smoke.c::main"},
			{kind: "manual", ref: "実機でスクリプトを実行し ld / net の効果を確認する", method: "device"},
		]
	},
	{
		id:         "REQ-0015"
		title:      "スクリプトの暴走対策"
		statement:  "スクリプトのハンドラが時間予算（既定3000ms）を超えた時、システムは timeout_error を投げ、握り潰して回り続ける場合は VM を強制停止して破棄しなければならない。VM のヒープは上限（既定2048KB）で制限しなければならない"
		type:       "quality"
		status:     "active"
		priority:   "must"
		stories:    ["US-005", "US-006"]
		depends_on: ["REQ-0014"]
		rationale: {
			why:    "利用者のスクリプトの不具合でファームウェア全体が停止・メモリ枯渇することを避けるため"
			source: "README.md スクリプト節「暴走対策」「スタック/再帰対策」"
		}
		verification: [
			{kind: "test", ref: "components/script/test/host_hardening.c::main"},
		]
	},
	{
		id:         "REQ-0016"
		title:      "スクリプトのセーフモード"
		statement:  "前回の起動が panic またはウォッチドッグでスクリプト実行中に落ちた時、システムは main.be を自動で読み込まず、Web UI を先に起動して POST /api/scripts/safe_mode/clear で解除できるようにしなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-006"]
		depends_on: ["REQ-0015"]
		rationale: {
			why:    "スクリプト起因のクラッシュループから利用者が Web UI 経由で復旧できるようにするため"
			source: "README.md スクリプト節「セーフモード」"
		}
		verification: [
			{kind: "test", ref: "components/script/test/host_hardening.c::test_safe_mode"},
			{kind: "manual", ref: "実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する", method: "device"},
			{kind: "manual", ref: "実機でスクリプト実行中に panic させ、次の起動までに SD カードを抜いておき、挿し直した後の起動がセーフモードになることを確認する", method: "device"},
		]
	},
	{
		id:         "REQ-0017"
		title:      "スクリプトのファイル・OS アクセス遮断"
		statement:  "システムはスクリプトからのファイル・OS・sys・共有ライブラリ・バイトコード読み書きを無効にし、ファイルは ld.include（SD カードの loupedeck/scripts 配下）だけに限らなければならない"
		type:       "constraint"
		status:     "active"
		priority:   "must"
		stories:    ["US-006"]
		depends_on: ["REQ-0014"]
		rationale: {
			why:    "スクリプトが機器のファイルシステムや OS 機能を直接操作できないようにするため"
			source: "README.md スクリプト節「仕組みと制約」"
		}
		verification: [
			{kind: "test", ref: "components/script/test/host_smoke.c::no file io / no os module"},
		]
	},
	{
		id:        "REQ-0018"
		title:     "警告ゼロのファームウェアビルド"
		statement: "システムは ESP-IDF v6.0.1 / esp32p4 で、自前コンポーネントを -Wall -Wextra -Werror（未使用関数・未使用変数・非推奨宣言を含む）でビルドでき、自前ソースに警告が出てはならない"
		type:      "constraint"
		status:    "active"
		priority:  "must"
		stories:   ["US-008"]
		rationale: {
			why:    "警告を放置すると不具合の兆候を見逃すため"
			source: "docs/TESTING.md 1章、.github/workflows/build.yml"
		}
		verification: [
			{kind: "test", ref: ".github/workflows/build.yml::firmware"},
		]
	},
	{
		id:        "REQ-0019"
		title:     "ホストテストの行カバレッジ下限"
		statement: "システムは、ホストテストの合計行カバレッジが LD_COV_MIN_LINE（既定92%）未満のとき CI を失敗させなければならない"
		type:      "constraint"
		status:    "active"
		priority:  "must"
		stories:   ["US-008"]
		rationale: {
			why:    "テストの網羅が下がる回帰を CI で検出するため"
			source: "docs/TESTING.md 1章・3章"
		}
		measures: [{subject: "ci.host_test.line_coverage", op: ">=", value: 92, unit: "%"}]
		verification: [
			{kind: "test", ref: "scripts/host_coverage.sh::--fail-under-line"},
		]
	},
	{
		id: "REQ-0020"
		title: "Web UI と REST API の認証"
		statement: "システムは Web UI と REST API の利用に、パスワードでのログインか API トークンによる認証を要求しなければならない。認証なしで受け付けるのは、ログイン画面の表示（GET / と、画面を作る部品のファイル）、動作確認（GET /api/health）、認証状態の取得（GET /api/auth/status）、ログイン、ログアウト、パスワードが未設定の間の初回設定、REQ-0034 の設定で認証をオフにした API だけとしなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-007"]
		depends_on: ["REQ-0009"]
		rationale: {
			why: "スクリプト内のトークンや設定を LAN 内の誰からも読まれず、変えられないようにするため"
			source: "Issue #14、2026-12-23 の所有者の決定（Web 画面は必須、API は既定で必須とし設定でオフにできる）"
			decided_at: "2026-12-23"
		}
		verification: [
			{kind: "test", ref: "components/auth/test/test_auth_ops.c::test_operation_policy"},
			{kind: "review", ref: "scripts/check_auth_guards.sh が、公開する3つ以外の全ての Web ハンドラに認証の検査があることを CI で確認し、検査の区分が docs/AUTH.md の表と合うことをコードで確認する"},
			{kind: "manual", ref: "実機で、ログアウトしたブラウザで / を開くとログイン画面だけが出ることと、認証なしの curl で GET /api/config、GET /api/state、POST /api/press が 401 になることを確認する", method: "device"},
		]
	},
	{
		id:        "REQ-0021"
		title:     "USB-A ポートの VBUS 供給"
		statement: "システムは USB-A ホストポートの VBUS に 5V を供給し、Loupedeck Live を駆動できなければならない"
		type:      "constraint"
		status:    "active"
		priority:  "must"
		stories:   ["US-001"]
		rationale: {
			why:        "VBUS が供給されないと Loupedeck Live が起動しないため"
			source:     "README.md ハードウェア節。2026-12-23 に所有者が、給電ハブなどを挟まず本体の USB-A に直結して動いていると回答（確認用PR #68 の版の実機。main の版では未確認）"
			decided_at: "2026-12-23"
		}
		verification: [
			{kind: "manual", ref: "実機で給電ハブなどを挟まず本体の USB-A ポートに Loupedeck Live を直結し、起動してキー表示と操作が動くことを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0022"
		title: "SD カードなしでは起動しない"
		statement: "起動時に SD カードをマウントできない時、システムは Web UI・アクション・スクリプトを起動せず、2秒ごとにマウントを再試行し、マウントできたら自動で再起動しなければならない。カードをフォーマットしてはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		supersedes: ["REQ-0007"]
		rationale: {
			why: "書き込みによる内蔵フラッシュの劣化を避けるため、設定などの保存先を SD カードだけにするため"
			source: "Issue #29、2026-12-22 の所有者の決定"
			decided_at: "2026-12-22"
			tradeoff: "SD カードがない間は機器を使えない"
		}
		verification: [
			{kind: "manual", ref: "実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0023"
		title: "SD カード挿入のお願い表示"
		statement: "SD カードがない時、システムは Loupedeck のキー上に「SDカードを挿してください」と表示しなければならない。カードの中身を読めて、FAT でない時（パーティション表が GPT の時を含む）は「SDカードを読めません FAT32でフォーマットしてください」と表示しなければならない。接触不良などで中身を読み取れない時は、フォーマットを勧めてはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0022"]
		rationale: {
			why: "起動しない理由と直し方を、PC を使わずに本体だけで分かるようにするため"
			source: "Issue #29、2026-12-21 と 2026-12-22 の所有者の決定"
			decided_at: "2026-12-22"
		}
		verification: [
			{kind: "test", ref: "components/storage/test/test_storage.c::test_sd_message"},
			{kind: "manual", ref: "実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する", method: "device"},
		]
	},
	{
		id: "REQ-0024"
		title: "保存中の電源断で設定を失わない"
		statement: "設定・アイコン・フォント・スクリプトの保存中に電源が切れた時、システムは次の起動で、保存前または保存後のどちらかの完全なファイルを使わなければならない"
		type: "quality"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0022"]
		rationale: {
			why: "FAT のファイルの改名や上書きは途中で電源が切れると、ファイルが無くなったり別のファイルと中身が混ざったりするため"
			source: "Issue #29 決定事項「途中で壊れない書き方」、ESP-IDF v5.4.1 の components/fatfs/vfs/vfs_fat.c"
			decided_at: "2026-12-22"
		}
		verification: [
			{kind: "test", ref: "components/storage/test/test_storage.c::test_power_cut"},
			{kind: "manual", ref: "実機で設定の保存中に電源を抜くことを10回繰り返し、毎回起動して設定が残ることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0025"
		title: "SD カードの抜けの検知"
		statement: "SD カードへの書き込みに失敗し、カードが応答しない時、システムは要求元にエラーを返した後に再起動し、REQ-0023 の表示を出さなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0022", "REQ-0023"]
		rationale: {
			why: "このボードにはカード検出の配線がなく、書き込みエラーで判断するため"
			source: "Issue #29、2026-12-21 の所有者の決定"
			decided_at: "2026-12-21"
			tradeoff: "次に書き込むまで抜けたことに気づかない"
		}
		verification: [
			{kind: "manual", ref: "実機で動作中に SD カードを抜いて Web UI から保存し、エラーの後にキーへ挿入のお願いが出ることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0026"
		title: "内蔵フラッシュの設定の引き継ぎ"
		statement: "SD カードをこのファームウェアで初めて使う時に config.json がなく、内蔵フラッシュに以前のファームウェアの config.json があれば、システムは設定・アイコン・フォント・スクリプトを SD カードに写してから使わなければならない。写し終えるまでは次の起動でやり直し、設定の保存を断り、main.be を自動で動かしてはならない。引き継ぎは SD カードごとに1回だけとし、内蔵フラッシュの内容は変更してはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003", "US-006"]
		depends_on: ["REQ-0022"]
		rationale: {
			why: "更新で利用者の設定が消えたように見えることを避けるため"
			source: "Issue #29"
			decided_at: "2026-12-22"
		}
		verification: [
			{kind: "test", ref: "components/storage/test/test_storage.c::test_copy_remove"},
			{kind: "manual", ref: "以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する", method: "device"},
			{kind: "manual", ref: "実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0027"
		title: "内蔵フラッシュへ書き込まない"
		statement: "システムは動作中に、スクリプトのセーフモードの印、落ちた理由の要点、パスワードと API トークンの記録、Spotify の連携情報（Client ID と refresh token）、状態の確認とボタン操作の認証をオフにする設定、以前の PC 連携を解除済みにした印、動いたことのある最も新しいリリースの番号（いずれも NVS）以外を内蔵フラッシュに書き込んではならない"
		type: "constraint"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0016"]
		rationale: {
			why: "書き込みによる内蔵フラッシュの劣化を避けるため。セーフモードの印と落ちた理由は SD カードが不調でも残る必要があり、落ちた時と解除した時にしか書かない。パスワードと連携情報は、カードを抜かれても読まれないように内蔵フラッシュに残す。パスワードと API トークンの記録は、設定・変更・初期化した時などにだけ書く。Spotify の連携情報は、Spotify が新しい refresh token を返すと書くので、使っている間は普段1時間に1回ほどになる。認証をオフにする設定は、カードの差し替えや設定の復元で変わらないように NVS に置き、利用者が変えた時にしか書かない。以前の PC 連携を解除済みにした印は、内蔵フラッシュに残っている以前のペアリングを、カードへ写し直さないように残し、1回しか書かない。最も新しいリリースの番号は、カードを替えても古いリリースを見分けられるように残し、より新しいリリースが初めて起動した時にしか書かない"
			source: "Issue #29、2026-12-22 と 2026-12-23（パスワードと連携情報）、2026-12-26（最も新しいリリースの番号）の所有者の決定"
			decided_at: "2026-12-23"
		}
		verification: [
			{kind: "review", ref: "components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印、crashlog.c の要点、パスワードと API トークンの記録、Spotify の連携情報、認証をオフにする設定、以前の PC 連携を解除済みにした印、最も新しいリリースの番号（upgrade.c）だけであることをコードで確認する"},
		]
	},
	{
		id: "REQ-0028"
		title: "設定の世代履歴"
		statement: "変更された設定を保存した時、システムは置き換えられる前の設定を SD カードに1世代として残し、設定の history（0〜100、既定10）を超えた古い世代を削除しなければならない。内容が変わらない保存では世代を増やしてはならない。カードの空きが足りず前の設定を残せない時は、新しい設定の保存を優先し、残せなかったことを利用者に知らせなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003", "US-006"]
		depends_on: ["REQ-0024"]
		rationale: {
			why: "誤った変更をした後でも、数世代前までの設定に戻れるようにするため"
			source: "Issue #29、2026-12-22 の所有者の決定（既定10世代、設定で増減できる）"
			decided_at: "2026-12-22"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_history.c::test_history"},
			{kind: "test", ref: "components/config/test/test_config.c::config_validate"},
			{kind: "manual", ref: "実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0029"
		title: "履歴の設定に戻す"
		statement: "Web UI または POST /api/config/history/{番号}/restore で世代を選んだ時、システムはその設定を検証して保存し、戻す前の設定を履歴に残さなければならない。残す世代数の設定は戻す前の値を保たなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003", "US-006"]
		depends_on: ["REQ-0028", "REQ-0005"]
		rationale: {
			why: "残した世代を PC で SD カードを開かずに使えるようにし、戻し間違えても元に戻せるようにするため"
			source: "Issue #29、2026-12-22 の所有者の決定"
			decided_at: "2026-12-22"
		}
		verification: [
			{kind: "manual", ref: "実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0030"
		title: "落ちた理由の記録"
		statement: "panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動した時、システムは次の起動で、要点を NVS に直近4件、詳細とその時のスクリプトを SD カードに直近20件残さなければならない。詳細は、例外の種類と発生アドレス、レジスタ、スタックの一部、実行中のハンドラと組み込み関数とスクリプトの行番号、ファームウェアの版と ELF の識別子、空きメモリ、直前の操作とログを含まなければならない。起動の途中で落ちた時は要点だけでよい。同じ場所で起動のたびに落ち続ける時は、記録を増やさずに回数を残さなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-005", "US-006"]
		depends_on: ["REQ-0016", "REQ-0024"]
		rationale: {
			why: "シリアル接続のない設置先で落ちても、記録だけで後から原因を特定できるようにするため"
			source: "Issue #29、2026-12-22 の所有者の決定（後で読んで原因を特定できる内容を残す）"
			decided_at: "2026-12-22"
			tradeoff: "電源を抜くと、記録前の手がかりは消える"
		}
		verification: [
			{kind: "test", ref: "components/crashlog/test/test_crash.c::main"},
			{kind: "test", ref: "components/script/test/host_smoke.c::the script line of a native call is known"},
			{kind: "manual", ref: "実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0031"
		title: "スクリプトのログを SD カードに書かない"
		statement: "システムはスクリプトの print とエラーを RAM にだけ持ち、落ちた時の記録に含める直前の行を除いて、SD カードに書き込んではならない"
		type: "constraint"
		status: "active"
		priority: "must"
		stories: ["US-005", "US-006"]
		depends_on: ["REQ-0014", "REQ-0030"]
		rationale: {
			why: "出力が続くスクリプトで SD カードに書き続け、カードが劣化するのを避けるため"
			source: "Issue #29、2026-12-22 の所有者の決定（ログの書き込みもやめる）"
			decided_at: "2026-12-22"
			tradeoff: "落ちなかったエラーのログは、再起動すると消える"
		}
		verification: [
			{kind: "review", ref: "components/script で、スクリプトのログを SD カードに書く処理がないことを確認する"},
		]
	},
	{
		id: "REQ-0032"
		title: "スクリプトのデータの保存"
		statement: "スクリプトが ld.save(名前, 値) を呼んで値が変わった時、システムは2秒以内ごとにまとめて SD カードの loupedeck/script-data.json に保存し、再起動とスクリプトの再読込の後も ld.load(名前) で返さなければならない。値が変わらない時は書き込んではならない。小数は有効6桁に丸めてよい。全ての名前と値の合計が 32KB を超える保存は、例外で断らなければならない。起動時にファイルを読み取れなかった時は、元のファイルを上書きしないように保存を例外で断らなければならない。全消去の後は、動いていたスクリプトが古い値を書き戻せないように、スクリプトを読み込み直すまで保存を例外で断らなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0014", "REQ-0024"]
		rationale: {
			why: "カウンターや選んだ項目を、電源を入れ直しても続けて使えるようにするため。アクティブページとスクリプトが変えた表示は、カードの寿命を延ばすため自動では保存しない"
			source: "Issue #29 の 2026-12-17 の決定（スクリプトの保存データ）と、2026-12-22 の所有者の決定（自動保存をやめ、設定は保存ボタンを押した時だけ書く）"
			decided_at: "2026-12-22"
			tradeoff: "電源を切る直前の約2秒の変更は失われる。再起動すると active_page と設定どおりの表示から始まる"
		}
		verification: [
			{kind: "test", ref: "components/script/test/host_smoke.c::test_saved_data"},
			{kind: "test", ref: "components/config/test/test_script_data.c::main"},
			{kind: "manual", ref: "実機で押すたびに数を増やして ld.save するスクリプトを動かし、3秒待って電源を入れ直しても続きの数から始まることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0033"
		title: "最後に保存した日時の表示"
		statement: "Web UI は、今の設定を保存した日時を保存ボタンの隣に表示しなければならない。システムは日時を、保存する時にブラウザから受け取り、設定と同じ書き込みで SD カードに残さなければならない。日時のためだけに書き込んではならない。内容が変わらない保存では書き込まず、日時を変えずに、変更がなかったことを利用者に知らせなければならない。日時が分からない時は、日時の代わりに記録がないことを表示しなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003"]
		depends_on: ["REQ-0009", "REQ-0024"]
		rationale: {
			why: "設定は保存ボタンを押した時だけ残るので、どこまで保存したかを後から分かるようにするため"
			source: "2026-12-22 の所有者の決定（自動保存はせず、保存ボタンを押した時刻を UI に出す）"
			decided_at: "2026-12-22"
			tradeoff: "機器に時計がないので、操作したブラウザの時計がずれていれば、その分ずれる"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_config.c::test_saved_at"},
			{kind: "manual", ref: "実機で設定を変えて保存し、保存ボタンの隣の日時が変わること、画面を開き直しても電源を入れ直しても同じ日時が出ること、history を 0 にしても出ること、何も変えずに保存すると「変更がないので、書き込みませんでした」と出て日時が変わらないこと、設定を変えてから、時刻を送らずに保存する（X-LD-Time のない PUT）と「記録なし」になることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0034"
		title: "状態の確認とボタン操作の認証をオフにする設定"
		statement: "システムは、状態の確認（GET /api/state）とボタン操作（POST /api/press）の認証をオフにする設定を持ち、初期状態とパスワードを初期化した後は認証を要求しなければならない。オフの間も、Web UI と他の全ての API には認証を要求しなければならない。設定の変更は、パスワードでログインした利用者だけに許さなければならない。認証なしで応答する時、システムは REQ-0010 の検査を続け、Host が IP アドレスでも .local の名前でもない要求を断り、Loupedeck のシリアル番号と設定の内容を含み得る文言を応答に含めてはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003", "US-007"]
		depends_on: ["REQ-0010", "REQ-0020", "REQ-0035"]
		rationale: {
			why: "LAN 内の簡単な道具からトークンなしで状態を見てボタンを押せるようにしつつ、設定やパスワードは守るため。Host を限るのは、外部のサイトが自分のドメイン名をこの機器の IP アドレスに向け、利用者のブラウザから操作する攻撃を防ぐため"
			source: "2026-12-23 の所有者の決定（オフで外すのは状態の確認とボタン操作だけで、設定やパスワードの変更には認証を残す）"
			decided_at: "2026-12-23"
			tradeoff: "オフの間は、同じ LAN の誰でも割り当て済みのボタンを押せる。PC へのキー入力や家電の操作を割り当てていれば、それも実行される"
		}
		verification: [
			{kind: "test", ref: "components/auth/test/test_auth_ops.c::test_operation_policy"},
			{kind: "test", ref: "components/webui/test/test_webui_util.c::test_host_is_local"},
			{kind: "review", ref: "scripts/check_auth_guards.sh が、認証をオフにできるハンドラを h_state と h_press だけに限ることを CI で確認する"},
			{kind: "manual", ref: "実機で、Web UI の「連携」の「ほかのアプリからの操作」で設定をオフにすると認証なしの curl で GET /api/state と、X-LD-Request を付けた POST /api/press が通り、GET /api/config と POST /api/actions/test は 401 のままであることを確認する。認証なしの GET /api/state の応答に serial と note がなく、curl で Host ヘッダを evil.example に変えると 401 になることを確認する。電源を入れ直してもオフのままで、オンに戻すとすぐに 401 になり、パスワードを初期化して設定し直した後はオンであることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0035"
		title: "ボタン操作の API"
		statement: "POST /api/press でキーか丸ボタンの番号を受けた時、システムは本体でそのキーか丸ボタンを押した時と同じ割り当てを実行しなければならない。実行する内容を呼び出し側に指定させてはならない。この操作を、本体の物理操作によるパスワードの初期化に使わせてはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003"]
		depends_on: ["REQ-0004", "REQ-0009"]
		rationale: {
			why: "既存の POST /api/actions/test は任意の HTTP リクエストや PC へのキー入力を呼び出し側が指定できるので、認証をオフにする対象にできないため。割り当て済みのボタンを押すだけの操作を分けて用意する"
			source: "2026-12-23 の所有者の決定（認証をオフにした時に使えるのは状態の確認とボタン操作）"
			decided_at: "2026-12-23"
			tradeoff: "ダイヤルの回転と押し込みは対象外。本体は振動しない。Loupedeck が未接続でも、起動から60秒以内の右端の丸ボタンでも、割り当てを実行する"
		}
		verification: [
			{kind: "review", ref: "components/webui/webui.c の h_press が番号だけを受け取り、丸ボタンのイベントに remote を付け、main/main.c が remote のイベントを auth_service_button に渡さないことをコードで確認する"},
			{kind: "manual", ref: "実機で、POST /api/press の key と button で、割り当てたアクションの実行とページの切り替えが起きることを確認する。起動から60秒以内に button 7 を送り続けても、パスワードの初期化が始まらないことを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0036"
		title: "本体の画面での IP アドレスの確認"
		statement: "左端の丸ボタンを10秒押し続けた時、システムは離されるのを待たずに、設定の内容によらず、DHCP で取得した IP アドレスと mDNS のホスト名を Loupedeck のキー上に表示しなければならない。IP アドレスがない時は、取得中であること、LAN ケーブルを挿すこと、有線 LAN を使えないことのうち当てはまる1つを代わりに表示しなければならない。左端の丸ボタンのページの切り替えとスクリプトの on_button は、長押しになるかどうかによらず、ほかの丸ボタンと同じく押した時と離した時に実行しなければならない。表示中に本体のキー・ボタン・ダイヤルを押した時は、その割り当てを実行せずに元の表示へ戻し、押さないまま30秒たった時も戻さなければならない。パスワードが未設定の間は、長押しがなくても、セットアップコードの上下のキーに同じ内容を表示しなければならない。この表示にパスワードと API トークンを含めてはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-003", "US-001"]
		depends_on: ["REQ-0004", "REQ-0008", "REQ-0012"]
		rationale: {
			why: "IP アドレスが分からないと Web UI を開けず、mDNS の名前を使えない環境もあるため、ルーターの画面やシリアル接続なしに本体だけで確かめられるようにする。使うことの少ない機能なので、普段のボタンの動作を変えず、間違って開かない長さの長押しにする"
			source: "2026-12-23 の所有者の依頼と、2026-12-24 の所有者の決定（左端の丸ボタンは押した時に普段どおり動かし、そのまま10秒押し続けたら出す）"
			decided_at: "2026-12-24"
			tradeoff: "長押しの最初に、1ページ目への切り替えとスクリプトの on_button が動く。パスワードが未設定の間は、キー0〜11 の割り当てが動かない。表示は、そばにいる人にも見える"
		}
		verification: [
			{kind: "test", ref: "components/ipscreen/test/test_ip_screen.c::main"},
			{kind: "review", ref: "main/main.c が、remote の押下（POST /api/press）を ip_screen_ui_button と ip_screen_ui_touch に渡さないことをコードで確認する"},
			{kind: "manual", ref: "実機で左端の丸ボタンを押し続け、押した時に1ページ目へ切り替わり、10秒で離す前に IP アドレスとホスト名が出ること、そのアドレスで Web UI を開けること、キー・丸ボタン・ダイヤルのどれを押しても割り当てが動かずに戻ること、30秒で戻ることを確認する。10秒より前に離すと IP アドレスが出ないことと、右端の丸ボタンの長押しでパスワードを初期化できることも確認する。LAN ケーブルを抜くと案内に変わり、挿し直すと取得中を経て IP アドレスが出ることを確認する", method: "device"},
			{kind: "manual", ref: "実機でパスワードを初期化し、セットアップコードの上下に IP アドレスとホスト名が出ることと、パスワードを設定すると元のキー表示に戻ることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0037"
		title: "書き込み直しても利用者のデータを変えない"
		statement: "保存するデータの形式が同じファームウェアを通常の手順で書き込み直した時、システムは利用者の操作なしに、SD カードの設定・アイコン・フォント・スクリプトとその保存値、内蔵フラッシュのパスワード・API トークン・連携情報を変えてはならない。形式が新しくなるファームウェアを書き込んだ時、システムは設定・スクリプトの保存値・パスワード・API トークン・連携情報を、元のデータを失わないようにしてから新しい形式に変換し、利用者がそのまま使えるようにしなければならない。利用者が入れたアイコン・フォント・スクリプトは、形式が変わる時も変えてはならない"
		type: "quality"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0022", "REQ-0027", "REQ-0032"]
		rationale: {
			why: "ファームウェアの更新は本体の機能を新しくするための操作で、利用者が作った設定や登録したパスワード・連携を失う理由にはならない。更新のたびに作り直しや登録のやり直しが要ると、利用者は安心して更新できない。保存の形式を変えるのはシステムの都合なので、新しい形式に合わせる手間もシステムが引き受ける。アイコン・フォント・スクリプトは利用者のファイルそのものなので、書き換えない"
			source: "2026-12-23 の所有者の要望（書き込み直しても、変えた設定が消えないようにする）、2026-12-24 の所有者の決定（形式が変わる時の変換の対象を、設定だけに限らない）"
			decided_at: "2026-12-24"
			tradeoff: "設定以外の変換の仕組みは、その形式を初めて変えるファームウェアで作る。全消去を伴う書き込みは通常の手順に含めない。設定か NVS の形式が新しすぎて読めない時は、消さずに起動を止める（REQ-0051）"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_flash_again"},
			{kind: "test", ref: "components/nvskeep/test/test_nvs_keep.c::main"},
			{kind: "review", ref: "scripts/check_flash_layout.py が、保存領域の位置が変わらないことと、通常の書き込みが保存領域に触れないことを CI で確認する"},
			{kind: "manual", ref: "実機で、設定・アイコン・フォント・スクリプト・ld.save の値・パスワード・API トークン・連携を用意し、ファームウェアを idf.py flash で書き込み直して、すべてがそのまま使えることを確認する。保存の形式を変えるファームウェアを作った時は、前の形式のデータを入れた実機に書き込み、そのまま使えることと、元のデータが残ることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0038"
		title: "古い形式の設定の変換"
		statement: "システムは、保存する設定に形式の番号（format、1 からの整数）を書かなければならない。番号のない設定は、最初の形式（番号 1）の設定として扱わなければならない。起動時に、config.json の番号がこのファームウェアの形式より小さい時、システムは元のファイルを config.json.format-<番号> に控えてから、今の形式に変換して SD カードに書き、変換した設定で動かなければならない。控えるか書くのに失敗した時は、config.json を変えずに、変換した設定を RAM 上で使い、次の起動でやり直さなければならない。履歴から戻す設定と、受け取った設定（バックアップの読み込みを含む）も、古い形式なら変換してから検証しなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0005", "REQ-0024", "REQ-0028", "REQ-0037"]
		rationale: {
			why: "設定の形式が変わるのはファームウェアの都合で、古い形式の設定は壊れているのではない。更新しても利用者が作った設定をそのまま使い続けられ、作り直しも変換の操作も求めないようにする。変換に誤りがあっても元に戻せるように、変える前のファイルを残す"
			source: "2026-12-24 の所有者の決定（古い形式は、元のファイルを控えてから自動で新しい形式に変換して使う）"
			decided_at: "2026-12-24"
			tradeoff: "控えは形式の番号ごとに最新の1つだけ。番号のない設定は形式を変えないので、起動時には書き直さず、次に内容を変えて保存した時に番号が付く。変換した設定をカードに書けなかった時は、内容を変えない保存でも書き込み、日時も変わる"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_format.c::main"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_no_number"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_older_format"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_convert_not_stored"},
			{kind: "manual", ref: "実機で、番号のない config.json のカードを挿して起動し、設定がそのまま使え、何か1つ変えて保存すると format が書かれることを確認する。形式の番号を上げたファームウェアを作った時は、前の形式のカードで起動し、設定が使えることと、config.json.format-<番号> に元のファイルがあることを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0039"
		title: "新しすぎる形式の設定を残す"
		statement: "起動時に、config.json の形式の番号がこのファームウェアの扱える番号より大きい時、システムはそれを壊れた設定として扱わず、config.json を変えずに、初期設定を RAM 上だけで使って起動し、設定が新しい形式で残っていることを Web UI で知らせなければならない。利用者が設定を保存・復元・初期化する時は、先に config.json を config.json.format-<番号> に写し、写せなければ保存を断らなければならない。扱える番号より大きい形式の設定を受け取った時（バックアップの読み込みと、履歴からの復元を含む）は、断らなければならない"
		type: "functional"
		status: "superseded"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0038"]
		rationale: {
			why: "どのリリースのファームウェアを使うかは利用者が選べるべきで、古いほうに戻したことで設定を失ってはならない。設定が悪いのではなくファームウェアが古いだけなので、手を付けずに残し、新しいファームウェアを書き込み直せば元の設定で動くようにする"
			source: "2026-12-24 の所有者の決定（ファームウェアを古いほうに戻した時の、新しすぎる形式の設定は触らずに残す）"
			decided_at: "2026-12-24"
			tradeoff: "形式の番号を知らない以前のファームウェアに戻した時は働かない。古いファームウェアで使い続けられるように、利用者の保存は控えたうえで認める"
			retired_why: "どのリリースにも戻せるようにすることをやめ、アップグレードの一方向だけにしたため（2026-12-26 の所有者の決定）。起動時の動きは REQ-0051、新しすぎる設定を受け取った時は REQ-0052"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_format.c::main"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_newer_format"},
			{kind: "test", ref: "components/webui/test/test_storage_msg.js::storageMsg"},
			{kind: "manual", ref: "実機で、PC で config.json の format を 99 に書き換えて起動し、初期設定の表示と Web UI の案内が出ること、config.json が変わらないこと、番号を戻すと元の設定で動くことを確認する", method: "device"},
		]
	},
	{
		id:         "REQ-0040"
		title:      "内蔵アイコン"
		statement:  "システムは、ファームウェアに内蔵したアイコンを、キーとダイヤル横の画面に設定した色で表示しなければならない。内蔵アイコンは Web UI の一覧から選べ、SD カードにファイルがなくても表示できなければならない。設定がファームウェアの知らない名前を指す時は、設定を拒否せず、アイコンなしで表示しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004"]
		depends_on: ["REQ-0012"]
		rationale: {
			why:        "画像を用意してアップロードしなくても、キーの役割をアイコンと色で見分けられるようにするため"
			source:     "2026-12-23 の所有者の決定（見本6案のうち、暗い地に色つきアイコンの案をベースにする）"
			decided_at: "2026-12-23"
			tradeoff:   "知らない名前を受け入れるのは、アイコンの多いファームウェアで作った設定やバックアップを使う時に、アイコンだけのために設定全体を失わないため。アイコンの下の文字は小さい字の1行に固定し、大きさと位置の設定は使わない"
		}
		verification: [{
			kind: "test"
			ref:  "components/config/test/test_config.c::test_builtin_icon_refs"
		}, {
			kind: "test"
			ref:  "components/render/test/test_render_text.c::builtin_icon_find"
		}, {
			kind: "test"
			ref:  "components/webui/test/test_builtin_icons.js"
		}, {
			kind:       "acceptance"
			ref:        "実機で、Web UI の一覧から内蔵アイコンを選んで色を付け、キーとダイヤル横の画面を見る"
			observable: "選んだアイコンが、選んだ色で表示される"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0041"
		title:      "ダイヤル横の画面の量のバー"
		statement:  "内蔵アイコンを表示しているダイヤルで、音量のように大小のある量を扱う時、システムは、実際の量が分かっている間、ダイヤル横の画面にアイコンと一緒に量の数字とバーを表示しなければならない。その間は、説明の文字（ラベル）を表示せず、空いた場所を使って数字を大きく見せなければならない。アイコンのないダイヤルでは、ラベルを残し、残った場所に入る一番大きい数字を表示しなければならない。量が分からない間は、数字もバーも表示せず、ラベルを表示しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004"]
		depends_on: ["REQ-0040"]
		rationale: {
			why:        "音量が今どのくらいかを、回す前にひと目で分かるようにするため"
			source:     "2026-12-23 の所有者の決定（音量は、見本の案3のように実際のバーを表示する）、2026-12-31 の所有者の決定（アイコンと数字が出ていれば、説明の文字はいらない）"
			decided_at: "2026-12-23"
			tradeoff:   "同じアイコンのノブを並べると、数字が出ている間は、どちらがどちらか文字では分からない。アイコンか色を変えて見分ける。アイコンのないノブでは、何の数字か分からなくなるので、ラベルを残す。量が分かるのは、Spotify の音量のダイヤルと、スクリプトが ld.knob_value() で渡した値だけ。PC の音量は PC エージェントが値を送らないため、バーを表示しない"
		}
		verification: [{
			kind: "test"
			ref:  "components/config/test/test_config.c::test_builtin_icon_refs"
		}, {
			kind:       "acceptance"
			ref:        "実機で Spotify を再生し、音量のダイヤルを回す。次に、スマホなど別の機器で音量を変える"
			observable: "ダイヤル横の画面に、アイコン、大きな数字、バーだけが出て、「Volume」の文字は出ない。バーと数字が、どちらの時も実際の音量に合う"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0042"
		title:      "オン・オフを切り替えるキーの状態の表示"
		statement:  "オン・オフを切り替えると設定したキーについて、システムは今の状態を、キーの色と右上の点で表示しなければならない。アイコンとラベルの大きさと位置は、状態によって変わってはならず、内蔵アイコンのあるキーでは、オン・オフを切り替えないキーと同じでなければならない。状態が届いていない間と、状態の送り手とつながらなくなった後は、オンともオフとも表示してはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004", "US-005"]
		depends_on: ["REQ-0012"]
		rationale: {
			why:        "照明や再生が今どうなっているかを、押す前に分かるようにするため。古い状態や推測を本当の状態のように見せない"
			source:     "2026-12-23 の所有者の決定（トグルのボタンは見本の案3を取り入れる。状態が届いていない間はどちらとも出さない）、2026-12-31 の所有者の決定（キーのアイコンの大きさと位置をそろえ、オンとオフは文字でなく色と点で見分ける）"
			decided_at: "2026-12-23"
			tradeoff:   "オンとオフ、分からない状態を文字では出さない。アイコンが小さくなり、キーごとに位置がずれて見えるため。オンの中の違いのうち、色と点では分からないもの（1曲だけの繰り返し）は、点の代わりに2文字までの印で示す。アイコンのないキーのラベルは、点と重ならないように点の下に置く。画像のアイコンを設定したキーには、状態を出さない。状態が分かるのは、Spotify の再生・シャッフル・リピート、PC エージェントが知らせるミュート、スクリプトが ld.key_state() で渡した状態。スクリプトが渡した状態は、スクリプトが変えるまで残るので、送り手とつながらなくなったことはスクリプトが知らせる。Spotify の状態は、最後に取得できてから30秒以内に次の状態を取得できる見込みがなければ、分からないものとして扱う"
		}
		verification: [{
			kind: "test"
			ref:  "components/config/test/test_config.c::test_key_state"
		}, {
			kind: "test"
			ref:  "components/render/test/test_render_text.c::state_mark"
		}, {
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_op_state"
		}, {
			kind: "test"
			ref:  "components/script/test/host_smoke.c::key_state"
		}, {
			kind:       "acceptance"
			ref:        "実機で、Spotify の再生のキーをオン・オフを切り替えるキーに設定し、再生、一時停止、Spotify との連携の解除を順に行う"
			observable: "再生中はキー全体が色で塗られて右上に点が付き、一時停止中は塗られずに点だけが付き、解除した後は塗りも点もない。アイコンの大きさと位置は、どの時も隣のキーと同じ"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0043"
		title:      "最初から入っている設定"
		statement:  "設定ファイルのない SD カードで起動した時と「既定に戻す」を行った時、システムは、内蔵アイコンとラベルを付けたキーとダイヤルの例を持つ設定を入れなければならない。例のラベルは、改行せずに1行に全部が出る長さでなければならない。使える設定ファイルがカードにある時は、起動時にその設定を変えてはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004"]
		depends_on: ["REQ-0040", "REQ-0042"]
		rationale: {
			why:        "最初に見る画面で、実際に使う時の形と、できることが分かるようにするため。これまでの初期設定は文字だけのキー3つだった"
			source:     "2026-12-23 の所有者の要望（デモのデータにアイコンを設定し、実際に使えそうな UI に変える）、2027-01-01 の所有者の要望（ほかのボタンのレイアウトも確かめ、同様の問題があればあわせて直す）。言葉の選び方は、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-23"
			tradeoff:   "照明や PC の起動は、つなぐ先を書くまで何も起こさない例。ラベルは、内蔵フォントに日本語がないため英語。PC のショートカットは macOS のもの。ダイヤルの横の画面には14ドットの文字で46ドットの幅しかないので、「Volume」「Playlist」「Device」は入らず、「Vol」「Lists」「Player」とする"
		}
		verification: [{
			kind: "test"
			ref:  "components/config/test/test_config.c::test_default_config"
		}, {
			kind:       "acceptance"
			ref:        "設定ファイルのない SD カードを挿して、実機を起動する。次に、自分の設定が入ったカードで起動する"
			observable: "1回目は、アイコンとラベルの付いたキーが並ぶ。2回目は、自分の設定のまま表示される"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0044"
		title:      "Spotify との連携の方法"
		statement:  "利用者が Spotify で許可した後のブラウザの URL を貼り付けた時、システムは Spotify との連携を完了しなければならない。許可コードを、利用者のブラウザ、本システム、Spotify のほかの場所へ渡す仕組みを使ってはならない"
		type:       "constraint"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		rationale: {
			why:        "許可コードはアカウントの操作につながるので、通る場所は少ないほどよく、誰でも開ける場所に置いたページを連携の経路に加えるべきではないため"
			source:     "2026-12-24 の所有者の決定（中継ページは、セキュリティのリスクが心配なので現時点では公開しない）"
			decided_at: "2026-12-24"
			tradeoff:   "採らなかった案: 許可コードを機器へ渡すだけの中継ページを GitHub Pages に置く。URL を写して貼り付ける操作は無くなるが、公開したページの改ざんや転送先の取り違えが、連携の安全に関わるようになる。貼り付ける操作は残る。見直す時は、公開するページの守り方を先に決める"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_redirect_parse"
		}, {
			kind: "review"
			ref:  "components/spotify の redirect URI が 127.0.0.1 のままで、許可コードを受け取る入口が POST /api/services/<id>/auth/finish だけであることをコードで確認する"
		}]
	},
	{
		id:         "REQ-0045"
		title:      "Spotify の役割と操作の自由な配置"
		statement:  "システムは、Spotify のノブの役割を機器にあるどのノブにも、操作とジャケットの表示をどのキーにも割り当てられるようにしなければならない。ノブの役割の表示は、割り当てたノブの横の画面に出さなければならない。特定のノブやキーの位置を、動作の条件にしてはならない"
		type:       "functional"
		status:     "draft"
		priority:   "must"
		stories:    ["US-009"]
		rationale: {
			why:        "どのノブとキーが使いやすいかは、利き手、置き場所、ほかに割り当てている操作によって人ごとに違うので、配置は利用者が決めるものであるべきため"
			source:     "2026-12-24 の所有者の決定（ダイヤルの設定もボタンの位置も、利用者が任意の場所に置けることを前提にする）"
			decided_at: "2026-12-24"
			tradeoff:   "見本の配置（右の3つのノブと下の1段）は、Web UI でまとめて置く時の最初の値にだけ使う"
		}
	},
	{
		id:         "REQ-0046"
		title:      "選ぶノブは押した時に決まる"
		statement:  "プレイリストか再生先を選ぶノブを回した時、システムは候補の表示だけを変え、再生と再生先を変えてはならない。ノブを押した時に、表示している候補に決めなければならない。最後の操作から5秒たった時は、候補を取り消して元の表示に戻さなければならない。ただし、候補の名前を流している時（REQ-0058）は、名前を末尾まで1回見せ終えるまで取り消してはならない。待つのは、長くても30秒とする"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		rationale: {
			why:        "眺めているだけで曲が変わると、聴いている曲を気にせずに選ぶことができないため。何かが変わるのは、利用者が決めた時だけであるべき"
			source:     "2026-12-24 の所有者の決定（ノブで選び、押すと再生する形で進める）。2026-12-29 の所有者の決定（長い名前の候補は、流し終わってから取り消す）。再生先も同じにすることと、5秒と30秒という値は、開発側の案で、所有者の確認はまだない"
			tradeoff:   "回すのを止めて1秒で決まる前の動きより、押す手間は増えるが、意図しない再生は起きない。5秒は仮の値で、実機で使ってから見直す。名前の長い候補は、読んでいる途中で消えない代わりに、取り消されるまでが長くなる"
			decided_at: "2026-12-24"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_dial"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_inq"
		}, {
			kind:       "acceptance"
			ref:        "実機で Spotify を再生しながら、プレイリストのノブを回して5秒待つ。次に、もう一度回して押す"
			observable: "5秒待つ間は再生中の曲が変わらず、ノブの横の表示が元に戻る。押した時は、表示していたプレイリストの再生が始まる。ネットワークを外して押すとエラーが出て、その間に回すと新しい候補の名前が出る"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0047"
		title:      "プレイリストの中の曲を選ぶ"
		statement:  "システムは、プレイリストの曲を1曲ずつ選べるノブの役割を持たなければならない。同じページのほかのノブがプレイリストの候補を表示していればその曲を、無ければ再生中のプレイリストの曲を対象にしなければならない。候補の変え方、決め方、取り消し方は REQ-0046 と同じにしなければならない。曲の一覧を取得できないプレイリストの時は、ノブの横の画面に曲を選べないことを表示し、押した時にそのプレイリストを最初から再生しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0046"]
		rationale: {
			why:        "聴きたい曲が決まっている時に、何曲も送らずに、曲を見てから選べるべきため"
			source:     "2026-12-24 の所有者の決定（ノブでプレイリストを選び、その中の曲も選ぶ）。選べる曲の数、同じページのノブだけを組にすること、画面の文言は、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-24"
			tradeoff:   "Spotify が作ったプレイリストや、公開されていないほかの人のプレイリストなど、曲の一覧を取得できないものがある（2026年2月に、利用者のもの以外は取得できなくなると告知されたが、2026年12月に訂正された）。選べる曲は、1つのプレイリストの先頭から200曲まで。それより後ろの曲は、曲送りで進む"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_dial_prepare"
		}, {
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_songs"
		}, {
			kind:       "acceptance"
			ref:        "実機で、プレイリストのノブと曲のノブを同じページの別々の位置に置く。プレイリストのノブを回し、押さずに曲のノブを回して、押す。次に、Spotify が作ったプレイリストを候補にして同じ操作をする"
			observable: "曲のノブの横の画面に、候補のプレイリストの曲の名前が順に出て、押すとその曲から再生が始まる。Spotify が作ったプレイリストでは「No song list」と出て、押すと最初の曲から再生が始まる"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0048"
		title:      "選んでいる間もキーの表示と動作を変えない"
		statement:  "ノブでプレイリスト、曲、再生先のどれかを選んでいる間、システムは、候補を回しているノブの横の画面だけに表示し、どのキーの表示と動作も、選んでいることを理由に変えてはならない"
		type:       "constraint"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0045", "REQ-0046", "REQ-0050"]
		rationale: {
			why:        "再生や停止のように手元で急に使うキーは、いつ見ても同じ意味であるべきため。選んでいる間だけ絵が入れ替わると、どのキーが何をするのか分からなくなる"
			source:     "2026-12-26 の所有者の決定（実機で試して、選んでいる間に再生や停止のキーがジャケットに替わり、意味が分からなくなったため見直す）。12-25 に、使ってみて見直す前提で、候補を Spotify のキーに出すと決めていた"
			decided_at: "2026-12-26"
			tradeoff:   "前後の候補は同時に見えない。候補のジャケットは、キーより小さい横の画面の大きさになる"
		}
		verification: [{
			kind: "review"
			ref:  "main/main.c の redraw_all と on_ld_event が、選んでいる候補を参照しないことをコードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、再生のキーとプレイリストのノブを同じページに置き、ノブを回して候補を出したまま、再生のキーを押す"
			observable: "キーの表示はどれも変わらず、回したノブの横だけに候補が出る。押したキーは、いつもどおり再生と一時停止を切り替える"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0049"
		title:      "役割が1つのノブの押し込み"
		statement:  "役割を1つだけ割り当てたノブを、候補を表示していない時に押した時、システムは、そのノブに設定した押し込みのアクションを実行しなければならない。押してから2秒以内に実行を受け付けられない時と、押してから受け付けるまでに設定が変わった時は、実行してはならない"
		type:       "functional"
		status:     "active"
		priority:   "should"
		stories:    ["US-009"]
		depends_on: ["REQ-0045", "REQ-0046"]
		rationale: {
			why:        "切り替える役割が無いノブの押し込みは空いているので、音量のノブを押すと一時停止するような、手元で一番使う操作を利用者が置けるべきため。押してからだいぶ後に動くと、利用者の意図しない時に照明や音楽が切り替わるので、遅れた操作は捨てるべき。押した時に見えていた設定と違うアクションも、動くべきではない"
			source:     "2026-12-24 の所有者の決定（音量のノブを押すと再生と一時停止を切り替える見本で進める）。どのノブとアクションでも使えるように広げたことと、2秒という値は、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-24"
			tradeoff:   "役割が2つ以上のノブでは、押し込みは役割の切り替えに使うので、設定したアクションは動かない。2秒は仮の値で、1回ごとに、押した時刻から数える（0.2秒以内に続けて押した分は、最初の1回から数える）"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_dial"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_inq"
		}, {
			kind: "test"
			ref:  "components/webui/test/test_action_form.js::press action beside a dial"
		}, {
			kind:       "acceptance"
			ref:        "実機で、音量の役割だけのノブに、再生と一時停止を切り替えるアクションを押し込みとして設定し、再生中に2回押す"
			observable: "1回目で音楽が止まり、2回目で再生に戻る。どちらの時も音量は変わらない"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0050"
		title:      "ノブの横の画面のジャケット"
		statement:  "ノブの役割がプレイリストか曲を選ぶものか曲送りの時、システムは、名前を表示しているプレイリストか曲のジャケットを、そのノブの横の画面に、選んでいない時も、名前と並べて表示しなければならない。利用者が画像のアイコンを設定したノブでは、ジャケットの代わりにそのアイコンを表示しなければならない。役割を2つ以上割り当てたノブでは、候補を選んでいない間、今の役割が分かる印を名前に添えなければならない。プレイリストを選ぶノブでは、選んでいない時に、再生中のプレイリスト（一覧に無いものを含む）、無ければこの機器で最後に選んだもの、それも無ければ一覧の先頭を表示しなければならない。ジャケットには文字や記号を重ねてはならない。まだ決めていない候補を表示している間は、押すと決まることも表示しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0045", "REQ-0046"]
		rationale: {
			why:        "手元のノブを見れば、回していない時も何のノブかが絵で分かり、選んでいる時はまだ決まっていないことも分かるべきため。画像に何も重ねないのは、Spotify の表示の決まりでもある"
			source:     "2026-12-24 の所有者の決定（候補をジャケット付きで見ながら選ぶ）、2026-12-26 の所有者の決定（回していない時もジャケットを出し、まだ選んでいない時は一覧の先頭を出す）、2026-12-28 の所有者の決定（自分で画像を設定したノブではその画像を出し、役割の印は候補を選んでいない間だけ付ける）。「Press」という文言と、再生中のプレイリストを優先することは、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-28"
			tradeoff:   "横の画面は 60x90 で、名前は1行か2行しか出せない。長い名前は末尾を省く"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_img_core.c::test_queue"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_img_core.c::test_round"
		}, {
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_idle_list"
		}, {
			kind:       "acceptance"
			ref:        "実機を再起動し、プレイリストのノブと曲のノブを、どちらも回さずに見る。次に、それぞれを回して、少し待ち、候補を押して決める。最後に、役割を2つ割り当てたノブを、回さずに押して切り替える"
			observable: "回す前から、プレイリストのノブの横にはプレイリストのジャケットが、曲のノブの横には再生中の曲のジャケットが出ている。回すと、候補のジャケットと名前と「Press」の印に替わる。続けて回すと、止まった所のジャケットが先に出る。決めると印が消え、ジャケットの上には何も重ならない。役割を2つ割り当てたノブでは、ジャケットの下の印と名前が切り替わる"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0053"
		title:      "ジャケットの全体を見せる"
		statement:  "システムは、キーとノブの横の画面のジャケットを、縦横の比を変えずに、本体の縁に隠れない範囲へ全体が入る大きさで表示しなければならない。ジャケットの一部を切り取ったり、文字や記号を重ねたりしてはならない。プレイリストかアルバムを再生するキーには、利用者がアイコンを設定していなければ、そのジャケットを常に表示し、キーのラベルがあればその下に表示しなければならない。ジャケットを取得できない間は、キーを設定どおりに表示しなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0045"]
		rationale: {
			why:        "ジャケットは、何が選ばれるか、何が流れるかを一目で見分けるためのもので、端が欠けると見分けられないため。押すと何が流れるかは、押す前から分かるべき"
			source:     "2026-12-26 の所有者の決定（ジャケットは全部入るように縮小する。プレイリストのキーには、そのジャケットを常に出す）。切り取らず、重ねないことは、Spotify の表示の決まりでもある"
			decided_at: "2026-12-26"
			tradeoff:   "本体の縁は、キーの四辺の約5ドットと、横の画面の左右の約6ドット、上端の約7ドット、下端の約5ドットを隠す（実機の写真から測った）。そのため絵は、横の画面で 44x44、名前のあるキーで 56x56、名前のないキーで 76x76 になる"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_img_core.c::test_fit"
		}, {
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_covers"
		}, {
			kind:       "acceptance"
			ref:        "実機で、四辺に模様か文字のあるジャケットのプレイリストを、ラベルのあるキーと、上・中・下のノブに割り当てる。正面と、普段座る位置から見る"
			observable: "キーとノブの横のどれでも、ジャケットの四辺が欠けずに見え、キーでは下にラベルが出る。何も押さず、回さなくても、ジャケットは出たままになる"
			method:     "device"
		}]
	},
	{
		id: "REQ-0051"
		title: "ファームウェアはアップグレードだけ"
		statement: "起動時に次のどちらかに当てはまる時、システムは、保存されている設定・スクリプト・パスワード・API トークン・連携情報を変えずに、Web UI・アクション・スクリプトを起動せず、Loupedeck のキー上に「新しいファームウェアを書き込んでください」と表示し続けなければならない。(1) その本体で動いたことのある最も新しいリリースより、番号の小さいリリースである。(2) SD カードの config.json か、内蔵フラッシュの保存領域（NVS）が、このファームウェアの扱える番号より大きい形式で書かれている。リリースのファームウェアは、起動した時に自分の番号がそれまでで最も新しければ、その番号を NVS に残さなければならない。リリースのタグからビルドしたものでない開発中のビルドには (1) を当てはめず、番号も残してはならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0022", "REQ-0037", "REQ-0038"]
		supersedes: ["REQ-0039"]
		rationale: {
			why: "ファームウェアは新しいほうへだけ進むべきで、どの古いリリースに戻しても新しいデータを正しく扱えるようにすることは求めない。それを求めると、保存の形式や動きを変えるたびに過去のすべてのリリースとの組み合わせを考え続けることになり、漏れがあれば利用者のデータが壊れる。古いものが書き込まれた時は、データに触らずに止まり、何をすればよいかを本体だけで分かるようにする。そうすれば、新しいファームウェアを書き込むだけで元の状態に戻れる"
			source: "2026-12-26 の所有者の決定（ダウングレードを許可せず、アップグレードの一方向だけにする。古いものは設定に触らずに起動を止め、本体の画面で案内する）"
			decided_at: "2026-12-26"
			tradeoff: "新しいリリースに不具合があっても前のリリースには戻せず、直した新しいリリースを出す。USB での書き込みそのものと、この仕組みが入る前のファームウェアは止められない。番号を読めない時は、フラッシュの不調だけで使えなくしないように起動する"
		}
		verification: [
			{kind: "test", ref: "components/upgrade/test/test_upgrade.c::main"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_newer_format"},
			{kind: "test", ref: "components/storage/test/test_storage.c::test_sd_message"},
			{kind: "review", ref: "main/main.c の app_main が、nvs_keep_init と storage_mount の後、保存したデータを使うものを起動する前に、古いファームウェアかどうかを確かめて止めることをコードで確認する"},
			{kind: "manual", ref: "docs/TESTING.md 7章の「古いファームウェアを止める」と「NVS の形式が新しすぎる時」の手順で、キーに案内が出て Web UI につながらないこと、新しいほうを書き込み直すと設定・パスワード・連携がそのまま使えること、開発中のビルドは止まらないことを確認する", method: "device"},
		]
	},
	{
		id: "REQ-0052"
		title: "新しすぎる形式の設定を受け取らない"
		statement: "扱える番号より大きい形式の設定を受け取った時（バックアップの読み込みと、履歴からの復元を含む）、システムは、今の設定を変えずに断り、形式が新しすぎることと、ファームウェアを新しくしてから読み込み直せばよいことを知らせなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		depends_on: ["REQ-0038"]
		supersedes: ["REQ-0039"]
		rationale: {
			why: "新しい形式の設定は、このファームウェアには正しく読めず、古い形式への変え方も分からない。分かるところだけを使うと、設定が欠けたことに利用者が気づかないまま元の設定を失う。受け取らずに今の設定を守る。ファームウェアを新しくすれば同じ設定をそのまま読み込めるので、断る時に、次に何をすればよいかを伝える"
			source: "2026-12-26 の所有者の決定（新しすぎる形式は断り、ファームウェアを新しくしてから読み込み直すよう案内する）"
			decided_at: "2026-12-26"
		}
		verification: [
			{kind: "test", ref: "components/config/test/test_format.c::main"},
			{kind: "test", ref: "components/config/test/test_keep_settings.c::test_newer_received"},
			{kind: "test", ref: "components/webui/test/test_backup_ui.js"},
			{kind: "test", ref: "components/webui/test/test_backup_flow.js"},
			{kind: "manual", ref: "実機で、バックアップファイルの config の format を 99 に書き換えて読み込み、ファームウェアを新しくしてから読み込み直す案内が出て、今の設定が変わらないことを確認する", method: "device"},
		]
	},
	{
		id:         "REQ-0054"
		title:      "割り当てた機能を設定画面の絵に出す"
		statement:  "Web UI の本体の絵で、システムは、絵にあるキーとノブのうち機能を割り当てたすべてに、その機能の名前を常に表示しなければならない。ラベルもアイコンも無いキーとノブ、画面の知らない機能を割り当てたキーとノブも、割り当ての無いものと見分けられなければならない。URL のパスと引数、送る文字など、秘密を含みうる値は表示してはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-003"]
		rationale: {
			why:        "絵を見れば、どこに何を割り当てたかが、1つずつ選んで確かめなくても分かるべきため。何も出ない場所があると、設定していないように見える"
			source:     "2026-12-26 の所有者の決定（何の機能が設定されているかは、必ず出す。ジャケットは出さなくてよい）。文字を絵のすぐ下に出すこと、秘密を含みうる値を出さないことは、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-26"
			tradeoff:   "絵の縦の長さが、文字の分だけ増える。秘密を含みうる値を出さないので、同じ機器の同じ宛先へ別の値を送るキーは、同じ文字になる（見分けるにはラベルを付ける）"
		}
		verification: [{
			kind: "test"
			ref:  "components/webui/test/test_action_form.js"
		}, {
			kind: "test"
			ref:  "components/webui/test/test_preview.js"
		}, {
			kind:       "acceptance"
			ref:        "Web UI で、機能の一覧から「再生中の曲のジャケット」をキーへ、「プレイリストを選ぶ」をノブへ引いて置く"
			observable: "離すとすぐに、キーの下に「再生中の曲のジャケット」、ノブの下に「プレイリストを選ぶ」と出る。割り当ての無いキーとノブの下には何も出ない"
			method:     "manual"
		}]
	},
	{
		id:         "REQ-0057"
		title:      "Web 画面のラベルを本体と同じに見せる"
		statement:  "システムは、Web 画面に出す本体の絵で、キーとノブに設定されたラベルを、本体と同じ文字の大きさと改行で表示しなければならない。ただし、本体の内蔵フォントにない文字、利用者が登録したフォントを使っている時、サービスや PC などが本体の表示を差し替えている間は除く。ラベルを描くために、本体の応答を待ってはならない"
		type:       "functional"
		status:     "active"
		priority:   "should"
		stories:    ["US-003"]
		depends_on: ["REQ-0056"]
		rationale: {
			why:        "設定している時に、本体でどう見えるか（2行になる、終わりが省かれる）が分かり、収まる大きさや付け方を選べるべきため。設定画面は、待たずに使えることを優先する"
			source:     "2026-12-28 の所有者の決定（Web 画面で Spotify のジャケットが見られる必要はなく、表示の速さを優先する。文字だけ合わせる案を選び、この文面を承認した）"
			decided_at: "2026-12-28"
			tradeoff:   "採らなかった案: 本体が描いた絵をそのまま出す。アイコンやジャケットや「NOT PAIRED」まで同じになるが、本体が描いて送るのを待つ。自分のフォントを登録している時は、文字の幅が分からないので、大きさと改行は目安になる"
		}
		verification: [{
			kind: "test"
			ref:  "components/webui/test/test_label_fit.js"
		}, {
			kind: "review"
			ref:  "ファームウェアのビルドの CI（build.yml）で、scripts/check_label_font.py が、Web 画面の文字の幅と行の高さを、ファームウェアに入るフォントと比べる"
		}, {
			kind:       "acceptance"
			ref:        "ブラウザで Web 画面を開き、キーのラベルを「SmartHome」「Living Room Light」、ノブのラベルを「Dimmer」にして保存し、本体と見比べる"
			observable: "どのラベルも、触っていない時の本体と同じ所で改行され、同じ所が「...」になり、同じ大きさの割合で見える"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0056"
		title:      "本体の文字を縁に隠さず、大きさを変えずに見せる"
		statement:  "システムは、キーとノブの横の画面の文字を、本体の縁に隠れない範囲（キーは四辺から5ドット、横の画面は左右から6ドット、上の画面の上端から7ドット、下の画面の下端から5ドットより内側）に表示しなければならない。文字は、単語の間、日本語の文字の間、横の画面の「/」の後で改行してよい。名前（利用者が付けた名前と、サービスから届く曲やプレイリストなどの名前）は、設定した大きさ（大きさを設定できない場所では、その場所の決まった大きさ）で表示し、収まらないことを理由に小さくしてはならない。これらの場所の改行で全部が収まらない名前は、単語の途中でも改行しなければならない。それでも収まらない名前は、流している間（REQ-0058）を除いて、最後の行の終わりを「...」に替えなければならない。ジャケットと並べて1行で出す名前は、改行の対象としない。名前以外の文字（本体が出す案内、数値、状態）は、単語の途中で改行せず、全部が収まる大きさまで小さくしなければならない。小さくする下限は10ドットとする"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004"]
		depends_on: ["REQ-0012"]
		rationale: {
			why:        "名前の見え方は、自分で付けたものもサービスから届くものも同じであるべきため。名前の長さによって文字の大きさが変わると、並べたキーの見た目がそろわず、小さい文字は離れた所から読めない。短い名前は、操作しなくても全部読めるべきなので、大きさをそろえたまま、単語の途中でも改行する。案内と数値は、流している間を待たずに、ひと目で全部読めるべきため"
			source:     "2026-12-26 に所有者が実機の写真を示して「本体と Web 画面の見た目が違う」と伝えたこと、2026-12-29 の所有者の決定（自分で付けた名前も、サービスの名前と同じく、操作している間だけ流す。文字の大きさは変えず、1行に入らない名前は単語の途中でも改行する）。ジャケットと並べる名前を1行のままにすること、案内と数値を小さくすることと、10ドットという値は、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-29"
			tradeoff:   "採らなかった案: 自分で付けた名前は、全部が収まるまで小さくする。流す必要は無くなるが、名前によって大きさがばらばらになる。単語の途中では改行せず、終わりを「...」にする形も、「Volume」のような短い名前まで読めなくなるので採らなかった。採った形では、単語が途中で分かれて見え、改行しても入らない長い名前は、普段は終わりが見えない。ジャケットと並べる名前を2行にすると、名前の長さによってジャケットの大きさが変わるので、1行のままにする。カーニング（文字の組み合わせごとの詰め）はやめる。文字の幅を足し算だけで求められ、Web 画面でも同じ結果になるため"
		}
		verification: [{
			kind: "test"
			ref:  "components/render/test/test_render_text.c::test_fit"
		}, {
			kind:       "acceptance"
			ref:        "実機で、キーに大きさ「小」で「Meeting」「Speaker」、大きさ「中」で「Smart Home」「SmartHome」と設定し、ノブに大きさ「小」で「Volume」を、文字だけ、内蔵アイコン付き、値のバー付きで設定して、普段座る位置から見る。日本語のフォントを入れて、もう一度見る"
			observable: "どの文字も端が欠けない。「Meeting」と「Speaker」は1行に、「Smart Home」は2行に全部出る。「SmartHome」と「Volume」は大きさが変わらず、2行に全部出て、最後の1文字だけが次の行に落ちることはない。値の数字やバーと重ならない"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0058"
		title:      "収まらない名前を流して見せる"
		statement:  "システムは、収まらない名前（REQ-0056）を次の時だけ横に流し、先頭から末尾まで読めるようにしなければならない。今の曲の名前は、表示している間いつも流す。ノブで選んでいる候補の名前は、選んでいる間だけ流す。利用者が付けた名前は、そのキーかノブを操作している間だけ流す。操作している間とは、キーに触れるか、ノブを回すか押した時から、指を離し、末尾まで1回見せ終えるまでとする。それ以外の時は流してはならない。操作して出した名前は、出てから0.3秒ほどで流れ始めなければならない。流している名前をジャケットに重ねてはならず、流している間も、キーとノブの操作への反応を遅らせてはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004", "US-009"]
		depends_on: ["REQ-0056", "REQ-0046", "REQ-0050"]
		rationale: {
			why:        "曲名やプレイリスト名は、利用者が長さを選べず、終わりのほうに「Live」「Remix」のような違いが書かれていることも多い。いま見たい名前は、本体を見るだけで最後まで読めるべき。一方で、見ていない名前まで動くと目障りで、いま見たい名前が分からなくなる。操作した時は、もう本体を見ているので、待たせずに流れ始めるべき"
			source:     "2026-12-28 の所有者の決定（再生中の曲はいつも流し、プレイリストと曲の一覧は選んで操作している間だけ流す）、2026-12-29 の所有者の決定（自分で付けた名前も、操作している間だけ流す）、2026-12-31 に実機で見た所有者の決定（操作してから流れ始めるまでの間が気になるので、0.3秒ほどに縮める）。離した後も末尾まで1回見せることは、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-29"
			tradeoff:   "採らなかった案: 並んでいる名前を順に流す。操作しなくても全部読めるが、いつもどこかが動く。採った形では、キーに付けた長い名前を最後まで読むには、そのキーを押すことになり、割り当てた動作も実行される"
		}
		verification: [{
			kind: "test"
			ref:  "components/render/test/test_render_text.c::test_run"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_core.c::test_read"
		}, {
			kind: "review"
			ref:  "main/main.c の in_use と components/render/render.c の put_run が、流す名前を、今の曲、選んでいる候補、操作しているキーとノブの名前だけに絞ることを、コードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、収まらない長さの日本語と英語の曲を再生し、ノブの横と、再生中の曲のキーを見る。次に、プレイリストのノブを回して長い名前の候補で止める。最後に、大きさ「中」で「Living Room Ceiling Light Switch」と付けたキーに触れて、すぐ離す。流れている間に、音量のノブを回し、別のキーを押す"
			observable: "曲名はいつも流れ、候補の名前は選んでいる間だけ、キーの名前は触れてから末尾まで1回だけ流れて「...」の表示に戻る。候補とキーの名前は、操作してすぐに流れ始める。どれも先頭から末尾まで読め、ジャケットに重ならない。流れている間も、音量の数字とキーの反応が、流れていない時と変わらない"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0059"
		title:      "前に見たジャケットをすぐ出す"
		statement:  "システムは、一度表示したジャケットを、次に表示する時は、画像の取得を待たずに出さなければならない。電源を入れ直した後も、Spotify にプレイリストと曲を問い合わせた後は、同じとする。初めて表示するジャケットの取得は、キーとノブの操作への反応と、前に見たジャケットの表示を遅らせてはならない。そのために残す画像は、512枚まで、取得してから30日までとし、暗号化して保存し、連携を解除した時に消さなければならない。画像の保存は、取得した時だけ行い、設定、履歴、アイコン、スクリプトの保存を妨げてはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0050"]
		rationale: {
			why:        "ジャケットを見ながら選ぶ時、同じ絵を見るたびに待たされると、選ぶ手が止まる。待つのは、まだ手元に無い絵を初めて見る時だけであるべき。画像は取り直せるので、取り直せない設定などの保存を、画像のために危うくしてはならない"
			source:     "2026-12-31 に実機で見た所有者の決定（画像が出るまで3秒ほどかかるのが気になる。取得に時間がかかるなら、初回だけ遅いくらいにする。SD カードにも残す）。512枚と30日という値と、連携を解除した時に消すことは、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-31"
			tradeoff:   "Spotify の開発者向けの決まりが認めるのは一時的なキャッシュだけなので、30日たった画像は、前に見たものでも取り直す。SD カードを 8 MB 使う。1 枚につき 1 回カードに書く"
		}
		verification: [{
			kind: "test"
			ref:  "components/services/test/test_svc_img_card.c::test_file"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_img_card.c::test_choose"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_img.c::next_day"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_img.c::unused_for_long"
		}, {
			kind: "test"
			ref:  "components/services/test/test_svc_img.c::unlink_while_fetching"
		}, {
			kind: "review"
			ref:  "components/services/svc_img.c の card_worker と net_worker が、カードにある画像を取得の終わりを待たずに読み、カードへの書き込みを取得した時だけ行い、失敗しても設定の保存に関わる処理を呼ばないことを、コードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、プレイリストのノブを端まで回して、初めてのジャケットが出るまでを見る。次に、逆に回して戻る。1 分待って電源を入れ直し、時計が合ってから同じように回す。最後に連携を解除し、SD カードの loupedeck/cache を見る"
			observable: "待つのは初めてのジャケットだけで、戻る時と、電源を入れ直した後は、回すのに合わせてすぐ出る。その間も、キーの反応は変わらず、設定の保存もできる。連携を解除すると covers.bin が無くなる"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0060"
		title:      "押した瞬間に操作の結果を見せる"
		statement:  "再生・一時停止・シャッフル・リピートを切り替えるキーを押した時、システムは、その操作と、前にした操作への Spotify の返事を待たずに、操作した後の状態をキーに表示しなければならない。操作が失敗した時は、押す前の状態の表示に戻さなければならない。今の状態が分からない間と、再生中の機器がない時は、返事の前に結果を表示してはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0042"]
		rationale: {
			why:        "押したのに何も変わらないと、押せたかどうかが分からず、もう一度押してしまうため。押したことは、その場で分かるべき"
			source:     "2026-12-31 の所有者の決定（キーを押した瞬間に色を変え、失敗したら元に戻す）。状態が分からない間は出さないことは、REQ-0042 に合わせた開発側の案"
			decided_at: "2026-12-31"
			tradeoff:   "Spotify が操作を断った時は、一度変わった表示が戻る"
		}
		verification: [{
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_op_expect"
		}, {
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_asked"
		}, {
			kind: "review"
			ref:  "components/actions/actions.c が、キューに入れる前に queued(on) を、実行し終わった時と入れられなかった時に queued(off) を呼び、components/spotify/spotify.c の sp_queued と optimistic が、失敗した時に元の状態へ戻すことを、コードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、オン・オフを切り替えるキーにしたシャッフルと再生を押す。次に、ルーターの電源を抜いて、30 秒以内にもう一度押す"
			observable: "押すとすぐに色と文字が変わる。通信できない時は、変わった後に元へ戻る"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0061"
		title:      "Spotify に送る回数を抑える"
		statement:  "システムは、Spotify の再生の状態を、それを表示している間だけ、再生中は5秒、再生していない間は30秒より短い間隔で繰り返し聞いてはならない。ただし、利用者の操作の後と、状態を表示するページに変わった後の15秒は、再生していなくても5秒の間隔で聞いてよく、操作の直後には1回足して聞いてよい。Spotify が待つ時間を指定した時は、その時間が過ぎるまで、利用者の操作による要求のほかは送ってはならない"
		type:       "constraint"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0041"]
		rationale: {
			why:        "Spotify の API には回数の上限があり、短い間に続けて送ると、少ない回数でも断られることがある。断られると、操作もできなくなる。止まっている間の状態は、変わってもすぐに見る必要がない"
			source:     "2026-12-31 の所有者の決定（曲が止まっている間だけ、30秒ごとに聞く）、Spotify の開発者向けの文書（Rate limits、2026-12-31 に確認: 429 の時は Retry-After の秒数を待つ。割り当てを使い切った時の待ちは長いことがある）。15秒の間は5秒で聞くことは開発側の案"
			decided_at: "2026-12-31"
			tradeoff:   "止まっている間に、スマホなどほかの機器で再生を始めると、キーに出るまで最大で30秒ほどかかる"
		}
		verification: [{
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_poll"
		}, {
			kind: "review"
			ref:  "components/spotify/spotify.c で、Spotify への要求がどれも api か fetch_cover を通り、トークンの更新と oEmbed を含む 429 の答えのたびに back_off を呼び、poll_once、lists_work、songs_work、covers_work が、その時刻まで要求を送らないことを、コードで確認する"
		}]
	},
	{
		id:         "REQ-0062"
		title:      "Spotify の相手の機器がない間の表示"
		statement:  "Spotify に操作の相手になる機器（音を出すスマホ、PC、スピーカー）がないと分かっている間、システムは、相手がなければ働かないキーと、音量・曲送り・シークのノブを、使えないと分かる暗い表示にし、理由を短い文字で添えなければならない。操作の相手を選ぶキーとノブは、暗くしてはならない。相手がなくて操作が失敗した時は、失敗したことだけでなく、その理由を表示しなければならない。相手があるかどうか分からない間は、暗くしてはならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-009"]
		depends_on: ["REQ-0040", "REQ-0042"]
		rationale: {
			why:        "押しても何も起きないキーや、理由の分からないエラーは、壊れているように見える。押す前に、今は使えないことと、次に何をすればよいか（相手を選ぶ）が分かるべきため"
			source:     "2026-12-31 の所有者の決定（相手の機器がつながっていなければ、再生できないと分かるように、ボタンが無効になっている見た目にする）。プレイリストと曲を選ぶノブを暗くしないことは、開発側の案で、所有者の確認はまだない"
			decided_at: "2026-12-31"
			tradeoff:   "暗い間も、押せば Spotify へ送る。相手がないと答えた後でも、最後に使った機器で再生が始まることがあるため。プレイリストと曲を選ぶノブは、相手がなくても一覧を見られるので暗くせず、決めた時に理由を出す。理由を出している間、キーの名前は見えないが、アイコンで見分けられる。アイコンのないキーは、使えるようになるまで名前が見えない。再生中のジャケットのキーは、何も再生していないことを自分で表示するので、変えない。相手があるかどうかを知るために、Spotify のキーかノブがあるページを表示している間は、状態を定期的に読む"
		}
		verification: [{
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_needs_device"
		}, {
			kind: "review"
			ref:  "components/spotify/spotify.c の no_device が、状態を読めていない時と古い時に偽になることを、コードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、Spotify をどの機器でも開いていない状態にして、Music のページを見る。音量のノブを回し、シャッフルのキーを押す。次に、スマホで Spotify を開いて、Player のノブで選ぶ"
			observable: "初めは、前の曲、再生、次の曲、シャッフル、リピート、音量のキーと、音量・曲送り・シークのノブが暗く、「No device」と出る。機器を選ぶノブは明るく、「Player」と出る。回しても押しても「ERR」は出ない。機器を選ぶと、10秒以内に全部が元の色と名前に戻る"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0063"
		title:      "本体が選ぶアイコンの見た目"
		statement:  "利用者がアイコンもラベルも設定していないサービスのキーと、アイコンを設定していないサービスのノブに、システムは、役割を表す内蔵アイコンを、利用者が内蔵アイコンを設定したキーとノブと同じ大きさと位置で表示しなければならない。オンとオフがある役割のキーでは、今の状態を REQ-0042 と同じ形で表示しなければならない。曲のキーにジャケットを出せない時は、ジャケットと同じ場所に同じ大きさの代わりの絵を表示し、曲名と重ねてはならない。使えないキーは、アイコンの有無にかかわらず、同じ暗い表示でなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-004", "US-009"]
		depends_on: ["REQ-0040", "REQ-0041", "REQ-0042", "REQ-0053"]
		rationale: {
			why:        "並んだキーとノブは、誰がアイコンを選んだかによらず、同じ見方で読めるべきため。大きさや形、オンと使えない時の見せ方が混ざると、違いに意味があるように見える"
			source:     "2027-01-01 の所有者の決定（キーのアイコンをそろえる案はそのままでよい。ほかのボタンのレイアウトも確かめ、同様の問題があればあわせて直す）"
			decided_at: "2027-01-01"
			tradeoff:   "オンの色は、利用者が色を決めていないので Spotify の緑にする。PC エージェントとつながらないキーは、アイコンがなければ名前の代わりに理由（OFFLINE、NOT PAIRED）を出すので、つながるまで名前が見えない"
		}
		verification: [{
			kind: "test"
			ref:  "components/spotify/test/test_spotify_view_core.c::test_icons"
		}, {
			kind: "review"
			ref:  "components/render/render.c の render_key_face が、サービスのアイコンを、設定した内蔵アイコンと同じ draw_icon_key で描くことを、コードで確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機で、ラベルもアイコンもない Spotify のキー（再生、シャッフル、曲の一覧）と、アイコンのない音量のノブを設定し、最初から入っている設定のページと見比べる。シャッフルを切り替え、曲の一覧を開く"
			observable: "アイコンの大きさと位置が、ほかのキーとノブと同じ。シャッフルがオンの間はキー全体が緑で、右上に点が付く。音量の数字とバーは、アイコンを設定したノブと同じ大きさ。曲の一覧は、ジャケットが届く前も後も、曲名の位置が変わらない"
			method:     "device"
		}]
	},
	{
		id: "REQ-0055"
		title: "本体に保存できない時の知らせ"
		statement: "利用者の操作や登録した情報を本体に保存できない時、システムは、保存できていないことと、次にすることを、本体の画面か Web UI で知らせなければならない。今は効いている変更が再起動で元に戻る時は、そのことも知らせなければならない"
		type: "functional"
		status: "active"
		priority: "must"
		stories: ["US-006"]
		rationale: {
			why: "利用者は、変えたものが残ると思って次の行動を決めるので、残らないことと次にすることは、その場で分かるべきだから。再起動の後のことは、今の状態から変わってしまう時にだけ要る"
			source: "2026-12-26 の所有者の決定（保存できない時は知らせることを要求にする）、2026-12-28 の所有者の決定（再起動するとどうなるかの代わりに、次にすることを知らせる。今は効いている変更が再起動で元に戻る時だけは、そのことも知らせる）"
			decided_at: "2026-12-28"
		}
		verification: [
			{kind: "test", ref: "components/auth/test/test_auth_service.c::test_reset_not_saved"},
			{kind: "test", ref: "components/auth/test/test_auth_service.c::test_ops_not_saved"},
			{kind: "test", ref: "components/auth/test/test_auth_service.c::test_refused"},
			{kind: "test", ref: "components/webui/test/test_storage_msg.js"},
			{kind: "manual", ref: "docs/TESTING.md 7章の「NVS に保存できない時の表示」の手順で、Web UI の上と本体のキーに、保存できないことと次にすることが読める形で出ることを確認する", method: "device"},
		]
	},
	{
		id:         "REQ-0070"
		title:      "機能を引いて、または押して割り当てる"
		statement:  "Web UI で、利用者が一覧の機能をマウスでキーかノブへ引いて離した時、システムは、その機能をその場所に割り当てなければならない。同じ割り当ては、場所を押してから一覧の機能を押す操作でも、できなければならない。引いている間は置ける場所を示し、置けない場所で離した時は、何も変えずに理由を示さなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-003"]
		depends_on: ["REQ-0054"]
		rationale: {
			why:        "どの場所に何が入るかは、場所と機能を目で見て結び付けられるべきため。機能の種類を選んでから項目を埋める画面では、初めて使う人が何から始めるか分からない。引く操作は狭い画面と指ではしにくいので、押すだけの道も要る"
			source:     "2027-01-01 の所有者の決定（引いて置く操作で割り当てられるなら、一覧から引いて置く形にする）、2026-12-31 の所有者の決定（実機と同じ形の絵で結果を見せる。Loupedeck の純正アプリを参考に、直感的に使えるようにする）。置けない理由を示すことは開発側の案"
			decided_at: "2027-01-01"
			alternatives: ["文で組み立てる形（引いて置く操作がブラウザで動かない時の代わり）", "押した場所の横に一覧を開く形", "順番に案内する形", "機能を持ったまま続けて置く形"]
		}
		verification: [{
			kind: "test"
			ref:  "components/webui/test/test_place.js"
		}, {
			kind: "review"
			ref:  ".github/workflows/webui-browser.yml が、本物の Chrome と Safari で components/webui/test/browser/test_place_ui.js を動かし、一覧からキーとノブへマウスで引いて置けること、置けない所で何も変わらないこと、押すだけでも置けることを CI で確認する"
		}, {
			kind:       "acceptance"
			ref:        "実機の Web UI を Mac の Safari と Chrome で開き、「次の曲」を空のキーへ、「音量」をノブへ引いて離し、「本体に保存」を押す。スマートフォンで、空のキーの「＋」を押して機能を選ぶ"
			observable: "絵と本体の画面に同じものが出て、キーとノブがその通りに動く。スマートフォンでも、横にはみ出さずに置ける"
			method:     "device"
		}]
	},
	{
		id:         "REQ-0071"
		title:      "保存していない変更を示し、元に戻せる"
		statement:  "Web UI で利用者が設定を変えた時、システムは、変更をすぐに画面の絵へ出し、保存していない変更があることとその中身を示し、変更を1つずつ元に戻せるようにしなければならない。本体の設定は、利用者が保存を指示した時だけ書き換えなければならない。本体が受け付けない項目がある時は、保存せずに、直す場所を示さなければならない"
		type:       "functional"
		status:     "active"
		priority:   "must"
		stories:    ["US-003", "US-006"]
		rationale: {
			why:        "引いて置く操作は間違えて離すことがあるので、試して、見て、戻せるべきため。一方で SD カードの書き込みは寿命を縮めるので、書くのは利用者が決めた時だけであるべき。何がまだ本体に入っていないかが見えないと、保存を忘れるか、要らない変更まで保存してしまう"
			source:     "2026-12-22 の所有者の決定（SD カードへの保存は、保存ボタンを押した時だけ）、2026-12-31 に所有者へ見せた見本（保存していない変更の数、元に戻す、やり直す）。中身を並べることと、直す場所を開くことは開発側の案"
			decided_at: "2027-01-01"
			tradeoff:   "保存していない変更は、画面を閉じると消える（閉じる前にブラウザが確かめる）。元に戻せるのは、その画面を開いてからの60回まで"
		}
		verification: [{
			kind: "test"
			ref:  "components/webui/test/test_place.js"
		}, {
			kind: "review"
			ref:  ".github/workflows/webui-browser.yml が、本物の Chrome と Safari で、置いても本体への書き込みが起きないこと、元に戻せること、足りない項目がある時に保存せずその場所を開くこと、直すと保存できることを CI で確認する"
		}]
	},
	{
		id:         "REQ-0072"
		title:      "固定のプレイリストを共有リンクで登録する"
		statement:  "Web UI で、利用者が Spotify のプレイリストかアルバムの共有リンクを貼った時、システムは、それをプレイリストを選ぶノブの一覧に足し、並べ替えと取り外しができるようにしなければならない。リンクの形が違う時は、足さずに理由を示さなければならない。登録は、ノブの設定と Spotify の連携の画面の両方から、できなければならない"
		type:       "functional"
		status:     "active"
		priority:   "should"
		stories:    ["US-009"]
		depends_on: ["REQ-0045"]
		rationale: {
			why:        "Spotify の決まりで、Spotify が作ったプレイリストは一覧にも検索にも出せないので、利用者が渡せるのは共有リンクだけになる。何を貼ればよいか、貼った後にノブがどう変わるかは、画面だけで分かるべき"
			source:     "2026-12-31 の所有者の決定（固定のプレイリストのリンクを貼る所が分かりにくいので、設定画面の見直しに入れる）、Spotify の開発者向けの文書（2024-11-27 の変更: 新しいアプリでは、Spotify が作ったプレイリストを読めない）"
			decided_at: "2026-12-31"
			tradeoff:   "リンクを足すと、そのノブには足したものだけが出て、自分のプレイリストは出なくなる。画面には名前と絵が出ないので、リンクを開いて確かめる"
		}
		verification: [{
			kind: "test"
			ref:  "components/webui/test/test_place.js"
		}, {
			kind: "review"
			ref:  ".github/workflows/webui-browser.yml が、本物の Chrome と Safari で components/webui/test/browser/test_playlists.js を動かし、リンクを貼って足す、並べ替える、外す、保存することを CI で確認する"
		}]
	},
]
