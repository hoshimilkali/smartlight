# VB6816D の書き替え (簡略版) 第 2 部: USB 接続による読み出しと書き込み (vbpc)

[第 1 部](quick-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、USB 接続で読み出し、書き込む手順の要点です。

- 操作手順と出力の詳細、困ったときの対処方法は [詳細版の第 2 部](guide-2-vbpc.md) を参照してください。
- 電源は PC の USB だけから供給します。本製品は Raspberry Pi の線から外しておいてください。
- vbpc の表示は、Windows の表示言語が日本語なら日本語、それ以外では英語です (`$env:VB_LANG="en"` で英語にできます)。

## 3. USB 接続による読み出しと書き込み (vbpc)

### 3.1 用意するもの

- Windows 11 の PC
- ファイル: vbpc.exe、b1_fw7.jlp。このリポジトリから取得し、PC の C:\vb6816d にコピーしてください。
- 第 1 部でコピーした `origin_<BTIF>.bin` を、C:\vb6816d\backup\ にコピーしてください。

### 3.2 読み出しと書き込み

本製品を PC に差すと、モニタが**約 3 秒だけ** COM ポートになります。**先に vbpc を起動し、そのあと本製品を差す (差し直す)** 順にしてください。
差した直後に LED が 1 回点滅すれば、モニタが動いて USB が接続されています。点滅しない場合は、USB の接続を確認してください。USB 3 の青いポートに直接差すと接続できないことがあります。その場合は延長ケーブルを通すか、黒いポートに差してください。
vbpc がポートを閉じると、10 秒後に本製品は普段どおり起動します。

```powershell
PS C:\vb6816d> Unblock-File .\vbpc.exe
PS C:\vb6816d> .\vbpc.exe status
PS C:\vb6816d> .\vbpc.exe id
PS C:\vb6816d> .\vbpc.exe read 0 0x80000 a.bin
PS C:\vb6816d> .\vbpc.exe flash --dry-run a.bin
PS C:\vb6816d> .\vbpc.exe flash a.bin
```

| コマンド | 成功した場合の表示 |
|---|---|
| status | `COMn に接続しました` |
| id | `このターゲットの購入時のファームウェア: backup\origin_<BTIF>.bin` |
| read | `0x00000-0x7FFFF を a.bin に保存しました` (約 3 秒)。2 回読み出し、`Get-FileHash` の値が同じなら確実です |
| flash --dry-run | `保護セクタで異なる内容 0` |
| flash | `書き込み完了` (違いがない場合は `書き込むものはありません`) |

- 2 回目以降のコマンドは、前のコマンドの 10 秒あとに本製品が起動してから差し直してください。
- flash は違うセクタだけを書き込み、書き込む前の 512KB を `backup\backup_<BTIF>_<連番>.bin` に残します (前のバックアップと同じ内容なら作りません)。元に戻す場合は、そのファイルを flash してください。
- 新しい差分ファイルが公開された場合は、`.\vbpc.exe patch --dry-run <差分.jlp>` のあと `.\vbpc.exe patch <差分.jlp>` で書き込めます (`backup\origin_<BTIF>.bin` を使います)。
- 書き込んだファイルで動かなくなっても、モニタは毎回約 3 秒現れるので、先に vbpc を起動しておけば書き戻せます。
- コマンドとオプションの一覧は、`.\vbpc.exe --help` と [詳細版の 2.9 節](guide-2-vbpc.md#29-コマンドとオプションの一覧) を参照してください。

### 3.3 購入時の状態に戻す (clone)

第 1 部で作った `origin_<BTIF>.bin` を、Flash の全体に書き込みます。第 1 部と第 2 部で書き込んだ部分も、常駐のモニタも、すべて購入時の中身に戻ります。

```powershell
PS C:\vb6816d> .\vbpc.exe clone --dry-run backup\origin_0123456789abcdef0123.bin
PS C:\vb6816d> .\vbpc.exe clone backup\origin_0123456789abcdef0123.bin
```

| コマンド | 成功した場合の表示 |
|---|---|
| clone --dry-run | `書き込むセクタ 17、うち保護セクタ 4` (数は使い方で違う) |
| clone | `続行するには CLONE と入力して Enter を押してください` で `CLONE` と入力する。`Flash の全体がイメージ (ターゲットの BTIF を入れたもの)と一致しました` で成功 |

- 0123456789abcdef0123 は、そのターゲットの BTIF に置き換えてください。**別のターゲットの origin ファイルは書き込まないでください。**
- 途中で本製品を抜いたり、Ctrl+C で実行を止めたりしないでください。失敗した場合は `RETRY` と入力してやり直してください。
- 元に戻したあとは、追加の音声、COM ポート、キーボードの機能がなくなります (vbpc も使えなくなります)。もう一度改造する場合は、第 1 部の check から行ってください。
- vbpc で接続できない場合 (モニタが動かない場合) は、Raspberry Pi で `sudo VB_LANG=ja ./vbpi clone backup/origin_<BTIF>.bin` を実行してください。詳細は [詳細版の 2.8 節](guide-2-vbpc.md#28-困ったとき) を参照してください。
- 表示の例は [詳細版の 2.7 節](guide-2-vbpc.md#27-購入時の状態に戻す-clone) を参照してください。

---

[README に戻る](../README.md)
