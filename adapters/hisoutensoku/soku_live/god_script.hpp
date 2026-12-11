#pragma once
#include "god_commands.hpp"
#include "sure_v4/sdk_hud.hpp"
#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
#include <stdexcept>
extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

namespace fightlab_god {
namespace fs=std::filesystem;
using Fighter=SokuLib::CharacterManager;
using Object=SokuLib::ObjectManager;
struct Session {
    lua_State *vm{};
    fs::path scripts;
    const Fighter *fighter[2]{};
    std::vector<const Object*> objects[2];
    unsigned mask=0;
    int weather_delay=0;
    ~Session(){if(vm) lua_close(vm);}
    static Session &self(lua_State *l){return *static_cast<Session*>(lua_touserdata(l,lua_upvalueindex(1)));}
    static int arg(lua_State *l,int i){return luaL_checkint(l,i);}
    static int number(lua_State *l,double n){lua_pushnumber(l,n);return 1;}
    static int flag(lua_State *l,bool b){lua_pushboolean(l,b);return 1;}
    static int seat(lua_State *l){int s=arg(l,1);luaL_argcheck(l,s==0||s==1,1,"invalid seat");return s;}
    static const Fighter &side(lua_State *l){return *self(l).fighter[seat(l)];}
    void bind(const char *name,lua_CFunction f){lua_pushlightuserdata(vm,this);lua_pushcclosure(vm,f,1);lua_setglobal(vm,name);}
    void set(const char *name,double v){lua_pushnumber(vm,v);lua_setglobal(vm,name);}
    void boolean(const char *name,bool v){lua_pushboolean(vm,v);lua_setglobal(vm,name);}
    void check(int rc){if(rc)throw std::runtime_error(lua_tostring(vm,-1)?lua_tostring(vm,-1):"God AI Lua error");}
    static std::wstring wide(const std::string &name,UINT page){
        int n=MultiByteToWideChar(page,0,name.data(),int(name.size()),nullptr,0);
        std::wstring out(n,L' ');if(n)MultiByteToWideChar(page,0,name.data(),int(name.size()),out.data(),n);return out;
    }
    static std::string narrow(const std::wstring &name,UINT page){
        int n=WideCharToMultiByte(page,0,name.data(),int(name.size()),nullptr,0,nullptr,nullptr);
        std::string out(n,' ');if(n)WideCharToMultiByte(page,0,name.data(),int(name.size()),out.data(),n,nullptr,nullptr);return out;
    }
    std::string source(const std::string &name) const {
        auto filename=wide(name,CP_UTF8);
        if(filename.empty() || filename.find_first_of(L"/\\:")!=std::wstring::npos || filename==L".." || filename==L".")
            throw std::runtime_error("Invalid package script name");
        fs::path p=scripts/filename;
        if(!fs::is_regular_file(p))p=scripts/wide(narrow(filename,932),936);
        std::ifstream in(p,std::ios::binary);
        if(!in) throw std::runtime_error("Missing game package script "+name);
        std::string bytes((std::istreambuf_iterator<char>(in)),{});
        return narrow(wide(bytes,932),CP_UTF8);
    }
    static int load(lua_State *l){
        const char *name=luaL_checkstring(l,1);
        int rc;
        try{
            auto code=self(l).source(name);
            rc=luaL_loadbuffer(l,code.data(),code.size(),name);
        }catch(const std::exception &e){lua_pushstring(l,e.what());rc=1;}
        if(rc)return lua_error(l);
        lua_call(l,0,0);return 0;
    }
    static int bits(int key){
        static constexpr int diagonal[]{6,10,5,9};
        return key>=0 && key<10 ? 1<<key : key>=10 && key<=13 ? diagonal[key-10] : 0;
    }
    static int keys(lua_State *l,bool on){
        auto &m=self(l).mask;int b=bits(arg(l,1));
        if(b&3)m&=~3u;if(b&12)m&=~12u;
        if(on)m|=b;else m&=~unsigned(b);return 0;
    }
    static int box(lua_State *l,const Object &o,int i,bool attack){
        if(i<0||i>=5||i>=(attack?o.hitBoxCount:o.hurtBoxCount))return 0;
        const auto &b=attack?o.hitBoxes[i]:o.hurtBoxes[i];
        for(int v:{b.left,b.top,b.right,b.bottom})lua_pushnumber(l,v);return 4;
    }
    static const Object *object(lua_State *l){
        const auto &objs=self(l).objects[seat(l)];int i=arg(l,2);
        return i>=0 && size_t(i)<objs.size()?objs[i]:nullptr;
    }
    static int obj_data(lua_State *l){
        const auto *o=object(l);if(!o)return 0;
        const auto &v=*reinterpret_cast<const SokuLib::v2::GameObject*>(o);
        const double data[]{double(o->action),o->position.x,o->position.y,double(o->hp),double(o->image?o->image->number:-1),
           double(o->frameCount),o->speed.x,o->speed.y,double(v.handleId),double(o->hitBoxCount),double(o->hurtBoxCount),
           double(o->frameData?o->frameData->frameFlags.value:0),double(o->frameData?o->frameData->attackFlags.value:0)};
        for(double n:data)lua_pushnumber(l,n);return 13;
    }
    static const SokuLib::Card *card(const Fighter &p,int i){
        const auto &h=p.hand;
        if(i<0||i>=p.cardCount||p.cardCount>5||!h.handCardBase||h.handCardMax<=0||h.handCardMax>256||
           h.size!=p.cardCount||h.selectedCard<0||h.selectedCard>=h.handCardMax||
           SokuLib::activeWeather==SokuLib::WEATHER_MOUNTAIN_VAPOR)return nullptr;
        return h.handCardBase[(h.selectedCard+i)%h.handCardMax];
    }
    static int cost(const SokuLib::Card *c){
        return c ? std::max(1,int(c->cost)-(SokuLib::activeWeather==SokuLib::WEATHER_CLOUDY)) : -1;
    }
    static int special(lua_State *l){
        const auto &p=side(l);int n=arg(l,2);
        switch(n){
        case 10:return number(l,p.characterIndex==14?p.stateOfEnlightenmentTimeLeft:-1);
        case 19:return number(l,p.tenguFans);
        case 20:return number(l,p.grimoires);
        case 21:return number(l,p.drops);
        default:return luaL_error(l,"Unsupported God AI special field %d",n);
        }
    }
    void initialize(uint32_t seed){
        wchar_t dir[32768];auto len=GetEnvironmentVariableW(L"FIGHTLAB_GOD_SCRIPTS",dir,32768);
        if(!len||len>=32768)throw std::runtime_error("God AI script directory missing");
        scripts=dir;vm=luaL_newstate();if(!vm)throw std::bad_alloc();
        for(auto f:{luaopen_base,luaopen_math,luaopen_string,luaopen_table,luaopen_debug}){f(vm);lua_settop(vm,0);}
        for(auto name:{"dofile","loadfile","loadstring","load","module","getfenv","setfenv"}){lua_pushnil(vm);lua_setglobal(vm,name);}
        const char *keys_[]{"UP","DOWN","LEFT","RIGHT","A","B","C","D","AB","BC","DLEFT","DRIGHT","ULEFT","URIGHT"};
        for(int i=0;i<14;++i)set((std::string("ACT_")+keys_[i]).c_str(),i);
        set("TAG_MY",0);set("TAG_ENEMY",1);set("VK_F10",121);set("key_delay",0);set("data_delay",0);set("weather_delay",0);
        boolean("is_th123",true);boolean("is_th105",false);
        bind("print",[](lua_State*){return 0;});bind("require",load);
        bind("key_reset",[](lua_State*l){self(l).mask=0;return 0;});
        bind("key_on",[](lua_State*l){return keys(l,true);});bind("key_off",[](lua_State*l){return keys(l,false);});
        bind("get_key_stat",[](lua_State*l){return number(l,(self(l).mask&bits(arg(l,1)))!=0);});
        bind("get_real_key_stat",[](lua_State*l){return number(l,0);});
        bind("get_skill_lv",[](lua_State*l){const auto &p=side(l);int i=arg(l,2);return number(l,i>=0 && i<15 && !p.skillMap[i].notUsed?p.skillMap[i].level:-1);});
        bind("get_card_id",[](lua_State*l){auto c=card(side(l),arg(l,2));return number(l,c?c->id:-1);});
        bind("get_card_cost2",[](lua_State*l){return number(l,cost(card(side(l),arg(l,2))));});
        bind("set_weather_delay",[](lua_State*l){self(l).weather_delay=arg(l,1);return 0;});
        bind("get_obj_data",obj_data);bind("get_special_data",special);
        bind("get_hitarea",[](lua_State*l){return box(l,side(l).objectBase,arg(l,2),false);});
        bind("get_obj_attackarea",[](lua_State*l){auto o=object(l);return o?box(l,*o,arg(l,3),true):0;});
        bind("get_correction",[](lua_State*l){return flag(l,(side(l).correction&arg(l,2))!=0);});
        bind("get_fflags",[](lua_State*l){auto f=side(l).objectBase.frameData;return flag(l,f && (f->frameFlags.value&arg(l,2)));});
        bind("get_aflags",[](lua_State*l){auto f=side(l).objectBase.frameData;return flag(l,f && (f->attackFlags.value&arg(l,2)));});
        check(luaL_dostring(vm,god_commands));
        lua_getglobal(vm,"math");lua_getfield(vm,-1,"randomseed");lua_pushnumber(vm,seed);check(lua_pcall(vm,1,0,0));lua_pop(vm,1);
    }
    unsigned tick(const SokuLib::BattleManager &battle,unsigned seed){
        bool first=!vm;if(first)initialize(seed);
        fighter[0]=&battle.rightCharacterManager;fighter[1]=&battle.leftCharacterManager;
        const auto &me=fighter[0]->objectBase,&enemy=fighter[1]->objectBase;
        bool right=enemy.position.x>=me.position.x;
        for(int i=0;i<2;++i){
            const auto &p=*fighter[i];const auto &b=p.objectBase;
            auto &v=objects[i];v.clear();const auto &list=p.objects.list;
            auto node=list.head?list.head->next:nullptr;
            for(unsigned j=0;j<list.size && node && node!=list.head;++j,node=node->next)if(node->val)v.push_back(node->val);
            const std::string prefix=i?"enemy_":"my_";
            auto field=[&](const char *name,double val){set((prefix+name).c_str(),val);};
            field("char",p.characterIndex);field("hp",b.hp);field("rei",p.currentSpirit);field("rmax",p.maxSpirit);
            field("rei_stop",p.spiritRegenDelay);field("act",b.action);field("frame",b.frameCount);field("act_block",b.actionBlockId);
            field("dir",b.direction);field("air",p.airDashCount);field("hitstop",b.hitstop);field("timestop",p.timeStop);
            field("xspeed",b.speed.x);field("yspeed",b.speed.y);field("img",b.image?b.image->number:-1);
            field("hitarea_n",b.hurtBoxCount);field("attackarea_n",b.hitBoxCount);field("obj_n",double(v.size()));
            field("fflags",b.frameData?b.frameData->frameFlags.value:0);field("aflags",b.frameData?b.frameData->attackFlags.value:0);
            field("combo",p.combo.nbHits);field("dam",p.combo.damages);field("limit",p.combo.limit);field("rate",p.combo.rate);
            field("correction",p.correction);field("attack_power",p.attackPower);field("defense_power",p.defensePower);field("speed_power",p.speedPower);
            auto c=card(p,0);field("spell",SokuLib::activeWeather==SokuLib::WEATHER_MOUNTAIN_VAPOR?0:500*p.cardCount+p.cardGauge);
            field("card",c?c->id:-1);field("win_count",p.score);
            if(!i)boolean("is_card_use",c && cost(c)<=p.cardCount);
        }
        set("x",me.position.x);set("ex",enemy.position.x);set("y",me.position.y);set("ey",enemy.position.y);
        auto dx=std::floor(std::abs(me.position.x-enemy.position.x)),dy=std::floor(std::abs(me.position.y-enemy.position.y));
        set("dis",dx);set("dis_x",dx);set("dis_y",dy);set("dis2",std::floor(std::hypot(dx,dy)));
        double nearest=10000,attack=10000;
        for(const auto *o:objects[1]){
            double d=std::abs(o->position.x-me.position.x);nearest=std::min(nearest,d);
            if(o->hitBoxCount)attack=std::min(attack,d);
        }
        set("obj_dis",attack);set("obj_dis2",nearest);
        set("front",right?3:2);set("back",right?2:3);set("d_front",right?11:10);set("u_front",right?13:12);
        set("d_back",right?10:11);set("u_back",right?12:13);boolean("is_dir_front",(me.direction>0)==right);
        set("weather_time",SokuLib::weatherCounter);set("weather2",SokuLib::displayedWeather);
        set("weather",SokuLib::displayedWeather==SokuLib::WEATHER_AURORA && SokuLib::weatherCounter>=1000-weather_delay?
            SokuLib::displayedWeather:SokuLib::activeWeather);
        set("stage_number",SokuLib::gameParams.stageId);set("bgm_number",SokuLib::gameParams.musicId);set("battle_time",battle.frameCount);
        if(first){lua_getglobal(vm,"require");lua_pushliteral(vm,"all_stand_by.ai");check(lua_pcall(vm,1,0,0));}
        lua_getglobal(vm,"god_tick");check(lua_pcall(vm,0,0,0));return mask;
    }
};
}
