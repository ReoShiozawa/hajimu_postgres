"""Opt-in private Unix-socket PostgreSQL regression for a revision workflow.

Never reads PGHOST/PGUSER/PGPASSWORD or connects to an existing database.
Starts and stops only its own temporary PostgreSQL cluster; TCP is disabled.
Requires local initdb/pg_ctl/psql and a built Hajimu postgres package.
"""
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

root=pathlib.Path(__file__).resolve().parents[1]
runtime=pathlib.Path(sys.argv[1]).resolve()
full="--existing-regressions" in sys.argv[2:]
q=lambda x: json.dumps(str(x),ensure_ascii=False)
commands={name:shutil.which(name) for name in ("initdb","pg_ctl","psql")}
assert all(commands.values()),"Local PostgreSQL binaries required (do not use an existing server)"

with tempfile.TemporaryDirectory(prefix="hajimu-local-pg-") as td:
    temp=pathlib.Path(td).resolve()
    cluster=temp/"db"; socket=temp/"socket"; socket.mkdir(mode=0o700)
    # Explicit environment prevents inherited credentials or service/host names.
    env={"PATH":"/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin",
         "HOME":str(temp),"PGHOST":str(socket),"PGPORT":"55429",
         "PGDATABASE":"postgres","PGUSER":"fixture_admin","PGCONNECT_TIMEOUT":"5",
         "PGPASSFILE":str(temp/"no-user-passfile"),"PGSERVICEFILE":str(temp/"no-user-servicefile"),
         "LC_ALL":"C"}
    def run(args,timeout=40,**kwargs):
        out=subprocess.run([str(a) for a in args],env=env,capture_output=True,text=True,timeout=timeout,**kwargs)
        assert not out.returncode,(args[0],out.stdout,out.stderr)
        return out.stdout
    run([commands["initdb"],"-D",cluster,"-U","fixture_admin","--encoding=UTF8",
         "--locale=C","--auth-local=trust","--auth-host=reject","--no-instructions"])
    started=False
    try:
        # Private directory + no TCP listener, no persistent service/launchd.
        opts=f"-h '' -k '{socket}' -p 55429 -c unix_socket_permissions=0700"
        run([commands["pg_ctl"],"-D",cluster,"-l",temp/"server.log","-o",opts,"-w","start"])
        started=True
        actual=run([commands["psql"],"-XAt","-v","ON_ERROR_STOP=1","-c",
                    "SELECT current_user, inet_server_addr() IS NULL, current_setting('listen_addresses')"])
        assert actual.strip()=="fixture_admin|t|",actual
        sql="""
CREATE ROLE fixture_reader LOGIN;
CREATE ROLE fixture_editor LOGIN;
CREATE SCHEMA revision_fixture;
CREATE TABLE revision_fixture.docs(id text PRIMARY KEY, rev bigint NOT NULL, body text NOT NULL);
INSERT INTO revision_fixture.docs VALUES ('a',9007199254740993,'initial'),('b',1,'not shared');
ALTER TABLE revision_fixture.docs ENABLE ROW LEVEL SECURITY;
ALTER TABLE revision_fixture.docs FORCE ROW LEVEL SECURITY;
GRANT USAGE ON SCHEMA revision_fixture TO fixture_reader,fixture_editor;
GRANT SELECT ON revision_fixture.docs TO fixture_reader,fixture_editor;
GRANT UPDATE(rev,body) ON revision_fixture.docs TO fixture_editor;
CREATE POLICY fixture_read ON revision_fixture.docs FOR SELECT TO fixture_reader,fixture_editor USING(id='a');
CREATE POLICY fixture_edit ON revision_fixture.docs FOR UPDATE TO fixture_editor USING(id='a') WITH CHECK(id='a');
"""
        run([commands["psql"],"-X","-v","ON_ERROR_STOP=1","-f","-"],input=sql)
        # These are actual independent connection principals and database
        # authority, not client-side checks or a claim of app authentication.
        source=temp/"revision.jp"
        source.write_text(f"""取り込む {q(root/"hajimu_postgres.hjp")} として P
変数 reader=P["接続"]("user=fixture_reader connect_timeout=5")
変数 writer=P["接続"]("user=fixture_editor connect_timeout=5")
変数 peer=P["接続"]("user=fixture_editor connect_timeout=5")
assert(is_null(reader)==偽,"reader connect")
assert(is_null(writer)==偽,"writer connect")
assert(is_null(peer)==偽,"peer connect")
assert(P["詳細実行"](reader,"SELECT inet_server_addr() IS NULL",[])[1][0][0],"Unix socket only")
assert(P["実行"](reader,"SELECT current_user",[])[0][0]=="fixture_reader","reader principal")
assert(P["実行"](writer,"SELECT current_user",[])[0][0]=="fixture_editor","writer principal")
assert(len(P["実行"](reader,"SELECT id FROM revision_fixture.docs",[]))==1,"reader sees only one")
assert(len(P["実行"](reader,"SELECT id FROM revision_fixture.docs WHERE id=$1",["b"]))==0,"unshared row hidden")
assert(is_null(P["詳細実行"](reader,"UPDATE revision_fixture.docs SET body=$1 WHERE id=$2",["forbidden","a"])),"reader cannot update")
assert(P["エラー種別"]()=="permission","actual SQL privilege")
assert(P["エラーコード"]()=="42501","permission code")
変数 before=P["実行"](writer,"SELECT rev::text FROM revision_fixture.docs WHERE id=$1",["a"])[0][0]
変数 old=P["実行"](peer,"SELECT rev::text FROM revision_fixture.docs WHERE id=$1",["a"])[0][0]
assert(before=="9007199254740993","64-bit exact revision identity")
assert(old==before,"same prior revision")
変数 update="UPDATE revision_fixture.docs SET rev=rev+1,body=$1 WHERE id=$2 AND rev=$3::bigint"
変数 bound="日本語; ' quoted and data"
assert(P["開始"](writer),"writer begins")
assert(P["詳細実行"](writer,update,[bound,"a",before])[2]==1,"correct revision")
assert(P["実行"](peer,"SELECT body FROM revision_fixture.docs WHERE id=$1",["a"])[0][0]=="initial","uncommitted invisible")
assert(P["確定"](writer),"writer commits")
assert(P["実行"](peer,"SELECT rev::text,body FROM revision_fixture.docs WHERE id=$1",["a"])[0][0]=="9007199254740994","new exact revision")
assert(P["実行"](peer,"SELECT body FROM revision_fixture.docs WHERE id=$1",["a"])[0][0]==bound,"bound text preserved")
assert(P["開始"](peer),"peer begins")
assert(P["詳細実行"](peer,update,["stale write","a",old])[2]==0,"stale revision affects zero")
assert(P["接続状態"](peer)=="transaction","zero rows is not a failed transaction")
assert(P["取消"](peer),"app must rollback conflict")
assert(P["詳細実行"](writer,update,["unshared","b","1"])[2]==0,"row policy denies hidden row")
assert(P["開始"](writer),"rollback test begins")
assert(P["保存点"](writer,"before_extra"),"savepoint")
assert(P["詳細実行"](writer,update,["discard","a","9007199254740994"])[2]==1,"temporary update")
assert(P["保存点に戻す"](writer,"before_extra"),"undo")
assert(P["保存点解放"](writer,"before_extra"),"release savepoint")
assert(P["確定"](writer),"commit no extra revision")
assert(P["実行"](reader,"SELECT rev::text,body FROM revision_fixture.docs WHERE id=$1",["a"])[0][1]==bound,"rollback preserved content")
変数 pool=P["プール作成"]("user=fixture_admin connect_timeout=5",1)
変数 lease=P["貸出"](pool)
assert(len(P["実行"](lease,"SET ROLE fixture_reader",[]))==0,"set role")
assert(P["実行"](lease,"SELECT current_user",[])[0][0]=="fixture_reader","role changed")
assert(P["返却"](pool,lease),"return clean lease")
変数 next_lease=P["貸出"](pool)
assert(P["実行"](next_lease,"SELECT current_user",[])[0][0]=="fixture_admin","pooled role restored")
assert(P["返却"](pool,next_lease),"new lease returned")
assert(P["プールを閉じる"](pool),"pool closed")
assert(P["閉じる"](reader),"reader closed")
assert(P["閉じる"](writer),"writer closed")
assert(P["閉じる"](peer),"peer closed")
表示("PASS local revision ACL, exact bigint identity, bound DML, optimistic conflict, rollback and pool role reset")
""",encoding="utf-8")
        result=run([runtime,source],cwd=temp)
        assert result.strip().startswith("PASS local revision ACL"),result
        print(result.strip())
        # An independent SQL oracle observes the persisted final rows.
        final=run([commands["psql"],"-XAt","-v","ON_ERROR_STOP=1","-c",
                   "SELECT id,rev::text,body FROM revision_fixture.docs ORDER BY id"])
        assert final.splitlines()==["a|9007199254740994|日本語; ' quoted and data","b|1|not shared"],final
        print("PASS independent PostgreSQL final-state oracle")
        if full:
            print(run([sys.executable,root/"regression.py",runtime],cwd=root,timeout=90).strip())
            print(run([sys.executable,root/"stress.py","postgres",runtime],cwd=root,timeout=180).strip())
    finally:
        if started or (cluster/"postmaster.pid").exists():
            run([commands["pg_ctl"],"-D",cluster,"-m","fast","-w","stop"])
