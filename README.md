# hajimu_postgres

PostgreSQL client for Hajimu · [v0.4.0](https://github.com/ReoShiozawa/hajimu_postgres/releases/tag/v0.4.0) · [API](#api) · [技術資料](docs/usage.md) · [変更履歴](CHANGELOG.md)

libpqを通じてPostgreSQLへ接続し、パラメーター付きSQLやページ単位の読み取りを実行します。

## 導入

[はじむ](https://github.com/ReoShiozawa/hajimu) v1.5.2 と最新の署名付き公式レジストリで確認しています。対象は macOS arm64、Ubuntu 24.04 x64、Windows x64 です。

```sh
# 新しいディレクトリでのみ初期化
hajimu pkg init
hajimu pkg add hajimu_postgres
hajimu pkg audit
```

既存プロジェクトは初期化せず、更新時は `hajimu pkg update hajimu_postgres` を実行します。名前が見つからない場合は[公式一覧の更新と実行環境の準備](https://github.com/ReoShiozawa/hajimu/blob/main/docs/PACKAGE_MANAGEMENT_V2.md)を確認してください。

| macOS | Ubuntu 24.04 | Windows・MSYS2 UCRT64 |
|---|---|---|
| `brew install libpq` | `apt install libpq-dev postgresql` | `pacman -S --needed mingw-w64-ucrt-x86_64-postgresql` |

ソースビルド用の開発ファイルも含みます。WindowsではUCRT64のbinをPATHに含めてください。

## 最初のプログラム

接続可能なサーバーと PGHOST、PGDATABASE、PGUSER が必要です。パスワードはコードに書かず、libpqのパスワードファイルを利用します。通常の query は NULL 以外を文字列で返します。

[examples/quickstart.jp](examples/quickstart.jp) をプロジェクト直下で `hajimu quickstart.jp` として実行します。

```jp
取り込む "hajimu_postgres" として P
変数 db = P["接続"]("connect_timeout=5")
if is_null(db):
    throw P["エラー"]()
end
変数 rows = P["実行"](db, "SELECT $1::integer + 1", [41])
表示(rows[0][0])
P["閉じる"](db)
```

出力例：

```text
42
```

## API

日本語名と英語名は同じ関数です。引数の順序も共通です。

| 日本語 | 英語と引数 |
|---|---|
| `接続` | `connect(conninfo)` |
| `CSV出力` | `export_csv(db, sql, params, path)` |
| `開始` | `begin(db)` |
| `確定` | `commit(db)` |
| `取消` | `rollback(db)` |
| `ページ取得` | `page(db, sql, params, limit, offset)` |
| `詳細ページ` | `page_info(db, sql, params, limit, offset)` |
| `実行` | `query(db, sql, params)` |
| `詳細実行` | `query_info(db, sql, params)` |
| `一括実行` | `execute_many(db, sql, rows)` |
| `待機時間` | `timeout(db, ms)` |
| `閉じる` | `close(db)` |
| `接続状態` | `connection_status(db)` |
| `疎通確認` | `ping(db)` |
| `再接続` | `reconnect(db)` |
| `プール作成` | `pool_create(conninfo, limit)` |
| `貸出` | `pool_acquire(pool)` |
| `返却` | `pool_release(pool, db)` |
| `プール状態` | `pool_stats(pool)` |
| `プールを閉じる` | `pool_close(pool)` |
| `列型OID` | `column_types(db, sql, params)` |
| `列名` | `columns(db, sql, params)` |
| `カーソル` | `cursor(db, sql, params)` |
| `カーソル列名` | `cursor_columns(cursor)` |
| `行取得` | `fetch(cursor, count)` |
| `カーソルを閉じる` | `close_cursor(cursor)` |
| `取引中` | `in_transaction(db)` |
| `保存点` | `savepoint(db, name)` |
| `保存点に戻す` | `rollback_to(db, name)` |
| `保存点解放` | `release_savepoint(db, name)` |
| `エラー種別` | `error_kind()` |
| `エラーコード` | `error_code()` |
| `COPY入力` | `copy_in(db, table, csv)` |
| `COPY出力` | `copy_out(db, sql)` |
| `エラー` | `last_error()` |

失敗時は次の操作の前に `P["エラー"]()` を確認してください。通常の戻り値が偽、空配列、0の場合と区別できます。制限とデータ形式は[技術資料](docs/usage.md)を参照してください。

追加 API（未公開）はソースビルド用です。 [Pooling and data types / 接続管理とデータ型](docs/usage.md)

## 開発とテスト

C++17、make、Python 3を使います。リポジトリ直下で実行してください。 テスト専用のPostgreSQLを起動し、PGHOST、PGDATABASE、PGUSERを設定してください。本番データベースでは実行しないでください。

```sh
# Homebrew の場合: export PATH="$(brew --prefix libpq)/bin:$PATH"
make test HAJIMU=/path/to/nihongo
```

修正PRには、変更前に失敗して変更後に成功する最小の例を添えてください。[不具合報告](https://github.com/ReoShiozawa/hajimu_postgres/issues/new)にはOS、はじむとパッケージの版、期待結果、実際の出力を記載し、認証情報や個人データは除いてください。

## ライセンス
[MIT License](LICENSE) © 2026 Reo Shiozawa。
[第三者の権利表示と再配布条件](THIRD_PARTY_NOTICES.txt)も参照してください。


### 将来の共有リビジョンの安全な更新（任意のローカル検証）

共有・認証をアプリに強制する機能ではありません。ローカル版は引き続きSQLiteなどを使えます。
PostgreSQLを利用する場合も、アプリ自身が信頼済みの主体をDBの権限へ適切に対応させ、
利用者ごとの行アクセス制御、変更権限、競合処理を別途設計する必要があります。

更新条件には文書IDと読み取ったリビジョンの両方を含めます。例：
UPDATE docs SET rev=rev+1, body=$1 WHERE id=$2 AND rev=$3::bigint。
詳細実行 の戻り値の変更行数が1なら想定した更新、0なら競合または権限上の不可視などです。
0行はSQLエラーではないため、アプリが他の未確定変更も含めて取消する必要があります。
巨大な整数リビジョンは文字列のまま扱い、パラメータとして渡します。
SELECTやページ取得の構文チェックは権限検査ではありません。SQLは信頼済みアプリが固定し、
データはパラメータで渡します。

次の明示的なテストは、すでにローカルにインストールされたPostgreSQL
（initdb、pg_ctl、psql）を使う場合にのみ実行できます。

    make all
    python3 tests/local_revision_contract.py /path/to/nihongo
    # 既存回帰・10万行のストレス試験も同じ隔離クラスタ内で実行:
    python3 tests/local_revision_contract.py /path/to/nihongo --existing-regressions

専用一時クラスタのUnixソケットのみ使用し、TCP接続・既存DB・既存PG環境変数・本番アカウントは利用しません。
合成ロールによる行/列権限、64bit精度、パラメータ付き更新、他接続からの未確定データ不可視、
古いリビジョンの拒否、保存点、プール返却時のロール初期化を実際のDBで検証します。
このテストはネットワーク協働や本番PDM認可の完成を示すものではありません。
