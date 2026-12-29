# hajimu_postgres の仕様と使用例

`エラー情報 / error_info()` はエラーがなければ `[]`、あれば
`["hajimu_postgres", 種別, コード, 説明]` を返します。種別とコードはDBのエラー情報です。
通常のAPIを次に呼び出す前に取得してください。`last_error()` と同様、照会だけではエラーは消えません。

[READMEに戻る](../README.md)

- CSV出力/export_csv(db, sql, params, path) はSELECTの結果をUTF-8 CSVに逐次保存し、ヘッダーを除く行数を返す。NULLは引用符なしの空欄。既存ファイルを置換するため、出力先にDB本体や他の重要ファイルを指定しない。表計算ソフトで数式として解釈されうる入力は事前に処理する。
- v1.5.1の実行系では配列を何万回も返すループでメモリ使用量が増える場合がある。大量出力にはCSV出力を使い、集計にはSQL側のGROUP BY等を推奨。

- ページ取得/page(db, sql, params, 件数, オフセット) と 詳細ページ/page_info(...) は SELECT の取得範囲をDB側で制限する。件数は1〜10000、オフセットは0始まり。末尾にセミコロンを付けない。一意なORDER BYを指定すること。巨大な表では WHERE id > $1 ORDER BY id とオフセット0で前回最後のIDから読み進める。複数ページで一貫した結果が必要なら適切な分離レベルのトランザクションを使用する。
- 通常のqueryは件数制限なし。pageも1行のサイズは制限しない。SQLはアプリケーションで管理し、外部の値は必ずパラメータに渡す。

- 開始/begin(db)、確定/commit(db)、取消/rollback(db) は成功時に真。二重開始・未開始での確定は失敗。PostgreSQLでSQLエラーが起きたら必ず取消してから再使用する。
- 詳細実行/query_info(db, sql, params) は [列名配列, 行配列, 更新件数]。SELECTの更新件数は0。重複した列名も順番を保持する。
- PostgreSQLの詳細実行はbool・int2/4/8・float4/8を基本型で返す。NUMERIC、日時、非有限値、絶対値が2の53乗以上の整数は文字列。通常の実行は従来どおり文字列とnull。
- 一括実行/execute_many(db, sql, 行配列) は1回準備した文を再利用。INSERT/UPDATE/DELETEのみ、RETURNINGなし。成功時は合計更新件数。途中失敗時は全件取消を試み、エラーに行番号を付ける。既存トランザクション内では拒否。通信切断で確定の成否が不明な場合、再送前にDBを確認する。
- 待機時間/timeout(db, ミリ秒) は0〜3600000。SQLiteはロック待機（初期3000、0で待機なし）、PostgreSQLはstatement_timeout（0で無制限）。接続時の上限は接続文字列で connect_timeout=5 のように秒単位で指定。
- バイナリはパラメータ1個を0〜255の整数配列にする。例：[[0,128,255]]。SQLiteはBLOBで保存し取得時は "0080ff"。PostgreSQLは $1::bytea として渡し、出力はサーバーのbytea_output設定に従う。桁数の多い数値や金額は文字列で渡す。
- ページ取得とCSV出力はPostgreSQLが解釈する単一SELECTを受け付けます。文字列中のセミコロンや `SELECT(1)` は利用できます。複数のSQL文を一度に実行することはできません。

```jp
取り込む "hajimu_postgres" として DB
変数 d = DB["接続"]("dbname=postgres connect_timeout=5")
DB["開始"](d)
変数 行一覧 = DB["詳細実行"](d, "SELECT $1::integer + 1 AS result", [41])
表示(行一覧[1][0][0])
DB["取消"](d)
DB["閉じる"](d)
```

上記は正常系の最小例。実際のアプリでは各操作直後に DB["エラー"]() を確認し、エラー内容を保存してから取消・切断する。

## 逐次取得 / Streaming reads (v0.4.0)

`columns` は行を取得せずに列名を返します。重複も空結果の列名も保持します。
`cursor` は負のハンドルを返し、`cursor_columns` は行を消費しません。
どちらもページ取得と同じ単一 SELECT の制限に従います。SQL は信頼できるものだけを使ってください。

```jp
取り込む "hajimu_postgres" として P
var d = P["connect"]("connect_timeout=5")
var sql = "SELECT CAST($1 AS INTEGER) AS n UNION ALL SELECT 2 ORDER BY n"
print(P["列名"](d, sql, [1]))
var c = P["cursor"](d, sql, [1])
if is_null(c):
    throw P["last_error"]()
end
print(P["カーソル列名"](c))
var rows = P["fetch"](c, 100)
while is_null(rows) == 偽:
    if len(rows) == 0:
        break
    end
    print(rows)
    rows = P["行取得"](c, 100)
end
if is_null(rows):
    throw P["エラー"]()
end
if is_null(P["close_cursor"](c)):
    throw P["last_error"]()
end
P["閉じる"](d)
```

`fetch` は1〜10000行ずつ、詳細実行と同じ型の二次元配列を返します。終端は空配列。
終端でも明示的に閉じてください。件数不正なら再試行可能、読取中の失敗時は自動解放。
接続ごとに1つだけで、開いている間は他の操作を拒否します。接続を閉じるとカーソルも無効になります。

Use a single trusted SELECT and bound values. `columns` describes it without fetching rows.
`fetch` returns up to 1–10000 typed rows per call, [] at EOF, null on failure.
Close even at EOF before reusing the connection. Invalid counts are retryable;
a read error or closing the connection invalidates the cursor. Row size is not bounded.

## エラーと取引 / Errors and transactions

`last_error`・`error_kind`・`error_code` は順不同で確認でき、次の通常操作で消えます。
種別は argument（入力等）、handle、busy、transaction、constraint、permission、sql、
io、cancelled など。コードは SQLSTATE（例：23505）。成功時・コードなしは空文字列。
`in_transaction` が真のときだけ保存点を操作できます。名前は空でなく、二重引用符を含まない63バイト以内。
保存点に戻した後も保存点は残ります。解放しても外側の取引は確定しません。
一括実行は従来どおり既存の取引内では使えません。

Read all diagnostics before any other operation, including rollback.
`error_code` returns SQLSTATE or an empty string. For partial recovery use
`begin` → `savepoint` → work → `rollback_to` on failure → `release_savepoint` → `commit`.
If recovery fails, roll back the whole transaction. Names must be 1–63 bytes without double quotes.

### PostgreSQL

単一行モードで取得します。途中で閉じると残りを読み捨てるため、時間がかかる場合があります。
最後の行の後にエラーが届く場合もあるので close_cursor の結果も確認してください。
取引中のSQL失敗時は保存点に戻すか取消が必要です。追加の種別は connection、data、copy です。

Single-row mode streams results without an implicit transaction. Early close drains remaining
rows and may block or report a late error. A failed transaction still counts as active.

### COPY (CSV)

```jp
P["実行"](d, "CREATE TEMP TABLE items(id integer, label text)", [])
print(P["COPY入力"](d, "items", "1,茶\n2,水\n"))
print(P["copy_out"](d, "SELECT * FROM items ORDER BY id"))
```

ヘッダーなしの UTF-8 CSV。入力は検索パス上の単一テーブル名（スキーマ修飾なし、最大63バイト）
と全列分の文字列を渡し、成功時は取込行数を返します。引用符なし空欄は NULL、引用した空文字は空文字。
出力はパラメータなしの単一 SELECT から文字列を返します。64 MiB 超過時は切断します。
大規模出力やパラメータ指定には export_csv を使用してください。通常の query で STDIN/STDOUT の
COPY モードに入ると従来通り切断します。接続を失うと未確定の操作は失われ得ます。

`copy_in` accepts an unqualified table name and headerless UTF-8 CSV in table order;
it returns the number of rows. `copy_out` accepts a trusted parameter-free SELECT and
returns headerless CSV text. Both use client-side COPY and honor the caller's transaction.
No binary COPY or server paths. Output above 64 MiB or a failed COPY termination
closes the connection. Use `export_csv` for larger results.

## 接続の再利用 / Connections and pooling

```jp
取り込む "hajimu_postgres" として P
var pool = P["プール作成"]("connect_timeout=5", 2)
var db = P["pool_acquire"](pool)
print(P["接続状態"](db))
print(P["ping"](db))
var sql = "SELECT $1::date, $2::jsonb, $3::integer[]"
var values3 = ["2026-12-30", "[1,2]", "{1,NULL,3}"]
print(P["column_types"](db, sql, values3))
print(P["詳細実行"](db, sql, values3)[1][0])
print(P["返却"](pool, db))
print(P["pool_stats"](pool))
P["pool_close"](pool)
```

- `connection_status` は通信しない状態取得：idle、transaction、failed（取消が必要）、busy（カーソル等）、disconnected。切断検知に遅れがあるため、取引外で `ping`（SELECT 1、疎通失敗は偽）を使います。`reconnect` は同じハンドルで再接続しUTF-8に戻します。取引中やカーソル使用中は拒否。以前の一時表・セッション設定は復元せず、失敗SQLも再送しません。切断時の確定結果は別途確認してください。
- 上限1〜16。作成時に1接続を確認し、必要時に追加します。貸出時は待機接続を疎通確認し、不良なら破棄します。空きなしは待たずに busy。`pool_stats` は [上限, 貸出中, 待機中]。単一実行スレッド用です。
- カーソルを閉じた後、元のプールに返却します。未確定取引を ROLLBACK、DISCARD ALL、UTF-8 再設定の順に処理。初期化開始後は失敗でも旧ハンドルが無効になり、失敗した接続は破棄されます。別プールへの返却・カーソル使用中の拒否では貸出は継続します。`close(db)` は返却せず破棄します。全貸出を終了してからプールを閉じてください。
- 接続文字列はプール存続中メモリに保持します。資格情報はlibpq設定を利用してください。永続データ、拡張固有の状態などは初期化対象外です。異なる信頼境界では共有しないでください。

Status is local. Ping outside transactions to check reachability. Reconnect starts a fresh
session on the same handle, never replays work, and rejects active transactions or cursors.
The synchronous pool issues fresh handles, fails fast when full, and checks idle connections
before reuse. Return rolls back unfinished work and runs DISCARD ALL plus UTF-8 setup.
A failed reset discards the connection. Close instead of returning to force disposal.
Use one trusted application context per pool. Check null and diagnostics after each operation.

## 日付・JSON・配列 / Dates, JSON and arrays

`column_types` は columns と同じ引数で、列順の型OID配列を返します（上例は [1082, 3802, 1007]）。
通常実行・詳細実行・カーソルのいずれも以下は文字列で、SQL NULL だけが null です。

| 型 / Type | 受け渡し / Representation |
|---|---|
| date, timestamp, timestamptz | ISO形式の文字列を渡し、必要なら時差も指定。出力は DateStyle と TimeZone に依存。固定表示には SQL で明示的に整形。 |
| json, jsonb | JSONテキストを明示キャスト。JSONの null は文字列 `"null"`。jsonb は空白やキー順を保持しません。 |
| PostgreSQL array | `"{1,NULL,3}"` 等の配列リテラルをパラメータで渡し型を指定。複雑な値は `ARRAY[$1::text,$2::text]` などを使用。引数内のはじむ配列は従来通りバイナリ用です。 |

Bind text with explicit SQL casts. Dates follow session display settings; timestamps with
time zone represent instants. JSON and arrays remain PostgreSQL text, not nested host values.
Use column OIDs to distinguish them, and SQL NULL for missing values. Host byte arrays
remain bytea parameters.
