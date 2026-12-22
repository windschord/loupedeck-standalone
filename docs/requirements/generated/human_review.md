# 人の判断が要る箇所（自動生成 / 手で編集しないこと）

要求の欠落と検証不能は機械で確定できないため、ここに挙げた項目を人が確認・承認する。

| 分類 | 対象 | 内容 |
|------|------|------|
| 未確認 | REQ-0001 | manual(実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する, device) 未確認 |
| 未確認 | REQ-0003 | manual(実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する, device) 未確認 |
| 未確認 | REQ-0004 | manual(実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する, device) 未確認 |
| 未確認 | REQ-0006 | manual(実機で config.json を壊して起動し、.bad の退避と /api/state の storage を確認する, device) 未確認 |
| 未確認 | REQ-0007 | manual(実機でマウント失敗を再現し、storage.degraded と非フォーマットを確認する, device) 未確認 |
| 未確認 | REQ-0008 | manual(実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する, device) 未確認 |
| 未確認 | REQ-0009 | manual(実機で curl により各エンドポイントの応答を確認する, device) 未確認 |
| 未確認 | REQ-0012 | acceptance(実機で設定したラベル・アイコン・背景色のキー表示を目視する, device) 未確認 |
| 未確認 | REQ-0014 | manual(実機でスクリプトを実行し ld / net の効果を確認する, device) 未確認 |
| 未確認 | REQ-0016 | manual(実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する, device) 未確認 |
| 未確認 | REQ-0016 | manual(実機でスクリプト実行中に panic させ、次の起動までに SD カードを抜いておき、挿し直した後の起動がセーフモードになることを確認する, device) 未確認 |
| 要求の確定待ち | REQ-0020 | draft のまま。active にするか判断が必要 |
| 要求の確定待ち | REQ-0021 | draft のまま。active にするか判断が必要 |
| 未確認 | REQ-0022 | manual(実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する, device) 未確認 |
| 未確認 | REQ-0023 | manual(実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する, device) 未確認 |
