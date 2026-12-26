#include "db.hpp"
#include <libpq-fe.h>
static Handles<shared_ptr<PGconn>> dbs;
static Value connectDb(int,Args a){
    shared_ptr<PGconn> db(PQconnectdb(str(a[0]).c_str()),PQfinish);
    check(bool(db),"接続を作成できません");
    check(PQstatus(db.get())==CONNECTION_OK,PQerrorMessage(db.get()));
    check(PQsetClientEncoding(db.get(),"UTF8")==0,"UTF8の設定に失敗しました");
    return dbs.add(db);
}
static Value closeDb(int,Args a){return dbs.close(a[0]);}

using Result=unique_ptr<PGresult,decltype(&PQclear)>;
static Result checked(PGconn* db,PGresult* raw){
    Result r(raw,PQclear);
    check(raw,PQerrorMessage(db));
    if(PQresultStatus(raw)!=PGRES_COMMAND_OK && PQresultStatus(raw)!=PGRES_TUPLES_OK){
        const char* code=PQresultErrorField(raw,PG_DIAG_SQLSTATE);
        throw runtime_error((code?string(code)+": ":"")+PQresultErrorMessage(raw));
    }
    return r;
}
static bool inTransaction(PGconn* db){
    auto state=PQtransactionStatus(db);
    check(state!=PQTRANS_UNKNOWN && state!=PQTRANS_ACTIVE,"接続状態を確認してください");
    return state!=PQTRANS_IDLE;
}
static void control(PGconn* db,const string& sql){
    if(sql=="COMMIT") check(PQtransactionStatus(db)!=PQTRANS_INERROR,"SQL失敗後は取消が必要です");
    checked(db,PQexec(db,sql.c_str()));
}
DB_TRANSACTIONS

static Value timeoutMs(int,Args a){
    control(dbs.get(a[0]).get(),"SET statement_timeout = "+to_string(integer(a[1],0,3600000)));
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
template<bool info> static Value query(int argc,Args a){
    auto db=dbs.get(a[0]).get();
    Params params(a[2]);
    string sql=querySql(argc,a);
    // Validate the unwrapped input as ONE PostgreSQL statement before nesting
    // it for pagination. The server understands quotes, comments, and dollar
    // strings; raw character searches cannot distinguish data from SQL.
    if(argc==5 && str(a[1]).find(';')!=string::npos) checked(db,PQprepare(db,"",str(a[1]).c_str(),int(params.values.size()),nullptr));
    auto r=PQexecParams(db,sql.c_str(),params.values.size(),nullptr,params.values.data(),nullptr,nullptr,0);
    check(r,PQerrorMessage(db));
    auto status=PQresultStatus(r);
    if(status==PGRES_COPY_IN || status==PGRES_COPY_OUT || status==PGRES_COPY_BOTH){
        PQclear(r);
        dbs.close(a[0]);
        throw runtime_error("COPYは非対応のため切断しました");
    }
    auto result=checked(db,r);
    vector<string> names;
    if(info) for(int j=0;j<PQnfields(r);j++) names.emplace_back(PQfname(r,j));
    auto out=hajimu_array();
    for(int i=0;i<PQntuples(r);i++){
        auto row=hajimu_array();
        for(int j=0;j<PQnfields(r);j++) hajimu_array_push(&row,cell(r,i,j,info));
        hajimu_array_push(&out,row);
    }
    string tag=PQcmdStatus(r);
    double changes=tag.rfind("SELECT",0)==0?0:atof(PQcmdTuples(r));
    return info?resultInfo(names,out,changes):out;
}
static Value exportCsv(int,Args a){
    auto db=dbs.get(a[0]).get();
    Params params(a[2]);
    Csv file(str(a[3]));
    auto sql=selectOnly(a);
    if(!PQsendQueryParams(db,sql.c_str(),params.values.size(),nullptr,params.values.data(),nullptr,nullptr,0))
        throw runtime_error(PQerrorMessage(db));
    double count=0;
    bool header=false,complete=false;
    try {
        check(PQsetSingleRowMode(db)==1,"単一行取得モードに移行できません");
        while(auto raw=PQgetResult(db)){
            Result row(raw,PQclear);
            auto status=PQresultStatus(raw);
            if(status!=PGRES_SINGLE_TUPLE && status!=PGRES_TUPLES_OK)
                throw runtime_error(PQresultErrorMessage(raw));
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
    check(complete,"検索結果が途中で終了しました");
    file.finish();
    return hajimu_number(count);
}
static Value many(int,Args a){
    auto db=dbs.get(a[0]).get();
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
PLUGIN("hajimu_postgres",API("接続","connect",connectDb,1),DB_API)
