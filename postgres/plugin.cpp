#include "db.hpp"
#include <libpq-fe.h>
struct Connection {
    shared_ptr<PGconn> db;
    int pool=0;
    PGconn* get() const{return db.get();}
};
static Handles<Connection> dbs;
static void initialize(PGconn* db){
    if(!db) fail("connection","接続を作成できません");
    if(PQstatus(db)!=CONNECTION_OK) fail("connection",PQerrorMessage(db));
    if(PQsetClientEncoding(db,"UTF8")!=0) fail("connection","UTF8の設定に失敗しました");
}
static shared_ptr<PGconn> connectNew(const string& conninfo){
    shared_ptr<PGconn> db(PQconnectdb(conninfo.c_str()),PQfinish);
    initialize(db.get());
    return db;
}
static Value connectDb(int,Args a){
    return dbs.add({connectNew(str(a[0]))});
}
DB_CONNECTION
[[noreturn]] static void pgFailure(PGconn* db,PGresult* r){
    auto field=r?PQresultErrorField(r,PG_DIAG_SQLSTATE):nullptr;
    string code=field?field:"", prefix=code.substr(0,2);
    string kind="sql";
    if(prefix=="08" || PQstatus(db)!=CONNECTION_OK) kind="connection";
    else if(prefix=="23") kind="constraint";
    else if(prefix=="25" || prefix=="3B" || prefix=="40") kind="transaction";
    else if(code=="42501" || prefix=="28") kind="permission";
    else if(code=="57014") kind="cancelled";
    else if(code=="55P03") kind="busy";
    else if(prefix=="22") kind="data";
    string message=r?PQresultErrorMessage(r):PQerrorMessage(db);
    fail(kind,(code.empty()?"":code+": ")+(message.empty()?"SQL実行失敗":message),code);
}


using Result=unique_ptr<PGresult,decltype(&PQclear)>;
static Result checked(PGconn* db,PGresult* raw){
    Result r(raw,PQclear);
    if(!raw || (PQresultStatus(raw)!=PGRES_COMMAND_OK && PQresultStatus(raw)!=PGRES_TUPLES_OK))
        pgFailure(db,raw);
    return r;
}
static bool inTransaction(PGconn* db){
    auto state=PQtransactionStatus(db);
    if(state==PQTRANS_UNKNOWN || state==PQTRANS_ACTIVE) fail("connection","接続状態を確認してください");
    return state!=PQTRANS_IDLE;
}
static void control(PGconn* db,const string& sql){
    if(sql=="COMMIT" && PQtransactionStatus(db)==PQTRANS_INERROR) fail("transaction","SQL失敗後は取消が必要です");
    checked(db,PQexec(db,sql.c_str()));
}
DB_TRANSACTIONS
DB_POINTS

static Value connectionStatus(int,Args a){
    auto db=dbs.get(a[0]).get();
    if(owned(a[0])!=cursors.end()) return textValue("busy");
    switch(PQtransactionStatus(db)){
    case PQTRANS_IDLE:return textValue("idle");
    case PQTRANS_INTRANS:return textValue("transaction");
    case PQTRANS_INERROR:return textValue("failed");
    case PQTRANS_ACTIVE:return textValue("busy");
    default:return textValue("disconnected");
    }
}
static bool healthy(PGconn* db){
    if(PQtransactionStatus(db)!=PQTRANS_IDLE) return false;
    Result probe(PQexec(db,"SELECT 1"),PQclear);
    return probe && PQresultStatus(probe.get())==PGRES_TUPLES_OK &&
           PQtransactionStatus(db)==PQTRANS_IDLE;
}
static Value ping(int,Args a){
    auto db=ready(a[0]);
    if(PQstatus(db)==CONNECTION_OK && PQtransactionStatus(db)!=PQTRANS_IDLE)
        fail("transaction","取引外で確認してください");
    return hajimu_bool(healthy(db));
}
static Value reconnect(int,Args a){
    auto db=ready(a[0]);
    if(PQstatus(db)==CONNECTION_OK && PQtransactionStatus(db)!=PQTRANS_IDLE)
        fail("transaction","再接続前に取引を終了してください");
    PQreset(db);
    initialize(db);
    return hajimu_bool(true);
}
struct Pool {
    string conninfo;
    int limit;
    vector<shared_ptr<PGconn>> idle;
};
static map<int,Pool> pools;
static Pool& getPool(int id){
    auto it=pools.find(id);
    if(it==pools.end()) fail("handle","無効なプールです");
    return it->second;
}
static int leased(int id){
    // close() and failed COPY may destroy leases without returning them.
    return int(count_if(dbs.objects.begin(),dbs.objects.end(),
                        [id](const auto& item){return item.second.pool==id;}));
}
static Value createPool(int,Args a){
    Pool pool{str(a[0]),integer(a[1],1,16),{}};
    pool.idle.push_back(connectNew(pool.conninfo));
    // Share the ID sequence with connections to prevent cross-handle aliasing.
    check(dbs.next<2147483647,"ハンドル上限");
    int id=++dbs.next;
    pools.emplace(id,std::move(pool));
    return hajimu_number(id);
}
static Value acquire(int,Args a){
    int id=integer(a[0]);
    auto& pool=getPool(id);
    if(leased(id)>=pool.limit) fail("busy","プールに空きがありません");
    while(!pool.idle.empty()){
        auto db=std::move(pool.idle.back());
        pool.idle.pop_back();
        if(healthy(db.get())) return dbs.add({db,id});
    }
    return dbs.add({connectNew(pool.conninfo),id});
}
static Value release(int,Args a){
    int id=integer(a[0]);
    auto& pool=getPool(id);
    auto db=ready(a[1]);
    auto lease=dbs.get(a[1]);
    if(lease.pool!=id) fail("handle","このプールの接続ではありません");
    // Consume the lease before cleanup. An error destroys the physical connection.
    dbs.close(a[1]);
    if(inTransaction(db)) control(db,"ROLLBACK");
    control(db,"DISCARD ALL");
    initialize(db);
    if(PQtransactionStatus(db)!=PQTRANS_IDLE) fail("connection","初期化に失敗しました");
    pool.idle.push_back(std::move(lease.db));
    return hajimu_bool(true);
}
static Value poolStats(int,Args a){
    int id=integer(a[0]);
    auto& pool=getPool(id);
    auto result=hajimu_array();
    hajimu_array_push(&result,hajimu_number(pool.limit));
    hajimu_array_push(&result,hajimu_number(leased(id)));
    hajimu_array_push(&result,hajimu_number(pool.idle.size()));
    return result;
}
static Value closePool(int,Args a){
    int id=integer(a[0]);
    getPool(id);
    if(leased(id)) fail("busy","貸出中の接続があります");
    pools.erase(id);
    return hajimu_bool(true);
}

static Value timeoutMs(int,Args a){
    control(ready(a[0]),"SET statement_timeout = "+to_string(integer(a[1],0,3600000)));
    return hajimu_bool(true);
}
struct Params {
    vector<string> strings;
    vector<const char*> values;
    explicit Params(const Value& row){
        int n=len(row);
        check(n<=65535,"引数が多すぎます");
        strings.resize(n);
        values.resize(n);
        for(int i=0;i<n;i++){
            auto& v=at(row,i);
            if(v.type==VALUE_NULL) continue;
            if(v.type==VALUE_ARRAY){
                auto data=bytesOf(v);
                strings[i]="\\x"+hexOf(data.data(),data.size());
            } else strings[i]=scalar(v);
            values[i]=strings[i].c_str();
        }
    }
};
// NUMERICや大きな整数は金額やIDの精度を保つため文字列のまま返す。
static Value cell(PGresult* r,int i,int j,bool typed){
    if(PQgetisnull(r,i,j)) return hajimu_null();
    const char* s=PQgetvalue(r,i,j);
    if(typed){
        switch(PQftype(r,j)){
        case 16: return hajimu_bool(*s=='t');
        case 20: case 21: case 23: case 700: case 701:{
            char* end=nullptr;
            double x=strtod(s,&end);
            if(end!=s && !*end && isfinite(x) && (PQftype(r,j)!=20 || abs(x)<9007199254740992.0))
                return hajimu_number(x);
        }}
    }
    return textValue(s);
}
static vector<string> labels(PGresult* r){
    vector<string> names;
    for(int j=0;j<PQnfields(r);j++) names.emplace_back(PQfname(r,j));
    return names;
}
template<bool types> static Value describe(int,Args a){
    auto db=ready(a[0]);
    Params params(a[2]);
    auto sql=selectOnly(a);
    checked(db,PQprepare(db,"",sql.c_str(),0,nullptr));
    auto desc=checked(db,PQdescribePrepared(db,""));
    check(PQnparams(desc.get())==int(params.values.size()),"引数の個数が一致しません");
    if(!types) return columnNames(labels(desc.get()));
    auto oids=hajimu_array();
    for(int i=0;i<PQnfields(desc.get());i++)
        hajimu_array_push(&oids,hajimu_number(PQftype(desc.get(),i)));
    return oids;
}
static Value rowValue(PGresult* r,int i,bool typed){
    auto row=hajimu_array();
    for(int j=0;j<PQnfields(r);j++) hajimu_array_push(&row,cell(r,i,j,typed));
    return row;
}
struct PgCursor:Cursor {
    shared_ptr<PGconn> db;
    Result current{nullptr,PQclear};
    bool pending=false;
    explicit PgCursor(Value id):Cursor(id),db(dbs.get(id).db){}
    ~PgCursor() override{
        if(pending && db.use_count()>1) while(auto r=PQgetResult(db.get())) PQclear(r);
    }
    void finish() override{
        // Early close still needs the terminal status (e.g. a late SQL error).
        while(pending) advance();
    }
    void advance(){
        current.reset(PQgetResult(db.get()));
        if(!current) fail("connection","検索結果が途中で終了しました");
        auto status=PQresultStatus(current.get());
        if(status!=PGRES_SINGLE_TUPLE && status!=PGRES_TUPLES_OK)
            pgFailure(db.get(),current.get());
        if(names.empty()) names=labels(current.get());
        if(status==PGRES_TUPLES_OK){
            current.reset();
            while(auto r=PQgetResult(db.get())) PQclear(r);
            pending=false;
        }
    }
    Value fetch(int count) override{
        // Wait for a complete batch before allocating values owned by the host.
        vector<Result> rows;
        while(pending && int(rows.size())<count){
            if(!current) advance();
            if(current) rows.push_back(std::move(current));
        }
        auto out=hajimu_array();
        for(auto& row:rows) hajimu_array_push(&out,rowValue(row.get(),0,true));
        return out;
    }
};
static Value openCursor(int,Args a){
    auto db=ready(a[0]);
    auto sql=selectOnly(a);
    Params params(a[2]);
    auto cursor=make_unique<PgCursor>(a[0]);
    if(!PQsendQueryParams(db,sql.c_str(),params.values.size(),nullptr,params.values.data(),nullptr,nullptr,0))
        pgFailure(db,nullptr);
    cursor->pending=true;
    check(PQsetSingleRowMode(db)==1,"単一行取得モードに移行できません");
    cursor->advance();
    return registerCursor(std::move(cursor));
}
template<bool info> static Value query(int argc,Args a){
    auto db=ready(a[0]);
    Params params(a[2]);
    string sql=querySql(argc,a);
    // Validate the unwrapped input as ONE PostgreSQL statement before nesting
    // it for pagination. The server understands quotes, comments, and dollar
    // strings; raw character searches cannot distinguish data from SQL.
    if(argc==5 && str(a[1]).find(';')!=string::npos) checked(db,PQprepare(db,"",str(a[1]).c_str(),int(params.values.size()),nullptr));
    auto r=PQexecParams(db,sql.c_str(),params.values.size(),nullptr,params.values.data(),nullptr,nullptr,0);
    if(!r) pgFailure(db,nullptr);
    auto status=PQresultStatus(r);
    if(status==PGRES_COPY_IN || status==PGRES_COPY_OUT || status==PGRES_COPY_BOTH){
        PQclear(r);
        dbs.close(a[0]);
        fail("copy","queryでのCOPYは非対応のため切断しました");
    }
    auto result=checked(db,r);
    auto out=hajimu_array();
    for(int i=0;i<PQntuples(r);i++) hajimu_array_push(&out,rowValue(r,i,info));
    string tag=PQcmdStatus(r);
    double changes=tag.rfind("SELECT",0)==0?0:atof(PQcmdTuples(r));
    return info?resultInfo(labels(r),out,changes):out;
}
static Value exportCsv(int,Args a){
    auto db=ready(a[0]);
    Params params(a[2]);
    Csv file(str(a[3]));
    auto sql=selectOnly(a);
    if(!PQsendQueryParams(db,sql.c_str(),params.values.size(),nullptr,params.values.data(),nullptr,nullptr,0))
        pgFailure(db,nullptr);
    double count=0;
    bool header=false,complete=false;
    try {
        check(PQsetSingleRowMode(db)==1,"単一行取得モードに移行できません");
        while(auto raw=PQgetResult(db)){
            Result row(raw,PQclear);
            auto status=PQresultStatus(raw);
            if(status!=PGRES_SINGLE_TUPLE && status!=PGRES_TUPLES_OK)
                pgFailure(db,raw);
            int cols=PQnfields(raw);
            if(!header){
                for(int j=0;j<cols;j++) file.field(PQfname(raw,j));
                file.endRow();
                header=true;
            }
            if(status==PGRES_TUPLES_OK){complete=true;continue;}
            for(int j=0;j<cols;j++) file.field(PQgetisnull(raw,0,j)?nullptr:PQgetvalue(raw,0,j));
            file.endRow();
            count++;
        }
    } catch(...){
        // 失敗時も次のSQLを送れる状態に戻す。
        while(auto pending=PQgetResult(db)) PQclear(pending);
        throw;
    }
    if(!complete) fail("connection","検索結果が途中で終了しました");
    file.finish();
    return hajimu_number(count);
}
static Value many(int,Args a){
    auto db=ready(a[0]);
    string sql=str(a[1]);
    bool prepared=false;
    return batch(db,a,[&](const Value& row){
        Params params(row);
        if(!prepared){
            checked(db,PQprepare(db,"",sql.c_str(),0,nullptr));
            auto desc=checked(db,PQdescribePrepared(db,""));
            check(!PQnfields(desc.get()),"一括実行ではRETURNINGを使用できません");
            prepared=true;
        }
        auto result=checked(db,PQexecPrepared(db,"",params.values.size(),params.values.data(),nullptr,nullptr,0));
        return atof(PQcmdTuples(result.get()));
    });
}
// Only client-side CSV. No caller-provided COPY clause, path or PROGRAM.
static Value copyIn(int,Args a){
    auto db=ready(a[0]);
    auto table=str(a[1]), csv=str(a[2]);
    check(!table.empty() && table.size()<=63,"テーブル名が不正です");
    unique_ptr<char,decltype(&PQfreemem)> name(PQescapeIdentifier(db,table.data(),table.size()),PQfreemem);
    if(!name) pgFailure(db,nullptr);
    string sql="COPY "+string(name.get())+" FROM STDIN WITH (FORMAT csv)";
    Result start(PQexecParams(db,sql.c_str(),0,nullptr,nullptr,nullptr,nullptr,0),PQclear);
    if(!start || PQresultStatus(start.get())!=PGRES_COPY_IN) pgFailure(db,start.get());
    bool ok=true;
    for(size_t pos=0;pos<csv.size();pos+=65536){
        int n=int(min<size_t>(65536,csv.size()-pos));
        if(PQputCopyData(db,csv.data()+pos,n)!=1){ok=false;break;}
    }
    if(PQputCopyEnd(db,ok?nullptr:"CSV transfer failed")!=1){
        dbs.close(a[0]);
        fail("connection","COPY送信失敗のため切断しました");
    }
    Result end(PQgetResult(db),PQclear);
    while(auto extra=PQgetResult(db)) PQclear(extra);
    auto result=checked(db,end.release());
    if(!ok) fail("connection","COPY送信失敗");
    return hajimu_number(atof(PQcmdTuples(result.get())));
}
static Value copyOut(int,Args a){
    auto db=ready(a[0]);
    auto select=selectOnly(a);
    checked(db,PQprepare(db,"",select.c_str(),0,nullptr));
    auto desc=checked(db,PQdescribePrepared(db,""));
    check(!PQnparams(desc.get()),"COPYはパラメータに非対応です");
    string sql="COPY ("+select+"\n) TO STDOUT WITH (FORMAT csv)";
    Result start(PQexecParams(db,sql.c_str(),0,nullptr,nullptr,nullptr,nullptr,0),PQclear);
    if(!start || PQresultStatus(start.get())!=PGRES_COPY_OUT) pgFailure(db,start.get());
    string csv;
    int n;
    try{
        char* buf=nullptr;
        while((n=PQgetCopyData(db,&buf,0))>0){
            unique_ptr<char,decltype(&PQfreemem)> chunk(buf,PQfreemem);
            check(csv.size()+size_t(n)<=64*1024*1024,"COPY結果が64 MiBを超えました");
            csv.append(buf,n);
        }
    }catch(...){
        dbs.close(a[0]);
        throw;
    }
    Result end(PQgetResult(db),PQclear);
    while(auto extra=PQgetResult(db)) PQclear(extra);
    checked(db,end.release());
    if(n!=-1) pgFailure(db,nullptr);
    return textValue(csv);
}
PLUGIN("hajimu_postgres",API("接続状態","connection_status",connectionStatus,1),
       API("疎通確認","ping",ping,1),API("再接続","reconnect",reconnect,1),
       API("プール作成","pool_create",createPool,2),API("貸出","pool_acquire",acquire,1),
       API("返却","pool_release",release,2),API("プール状態","pool_stats",poolStats,1),
       API("プールを閉じる","pool_close",closePool,1),API("列型OID","column_types",describe<true>,3),
       API("COPY入力","copy_in",copyIn,3),API("COPY出力","copy_out",copyOut,2),
       API("接続","connect",connectDb,1),DB_API)
