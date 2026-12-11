#pragma once
// Lua 5.1 controller primitives from th123ai/document.txt. Every yield is
// resumed by the game thread exactly once per active original-game update.
inline constexpr char god_commands[] = R"LUA(
local threads={}
function create_thread(name,...) local f=type(name)=="function" and name or _G[name]
  assert(type(f)=="function","unknown controller thread "..tostring(name))
  local args={...}
  threads[#threads+1]=coroutine.create(function() f(unpack(args)) end)
end
yield=coroutine.yield
function wait(n) for i=1,n do yield() end end
function key_event(k) key_on(k) wait(2) key_off(k) wait(2) end
function key_event2(k,j) key_on(k) key_on(j) wait(2) key_off(j) key_off(k) wait(2) end
function command(s)
  local i=1
  while i<=#s do
    local c=s:sub(i,i)
    if c=="(" then local e=assert(s:find(")",i,true)) wait(assert(tonumber(s:sub(i+1,e-1)))) i=e
    elseif tonumber(c) then
      key_off(ACT_LEFT) key_off(ACT_UP)
      local dir=({d_back,ACT_DOWN,d_front,back,false,front,u_back,ACT_UP,u_front})[tonumber(c)]
      if dir then key_on(dir) end
      yield()
    else key_event(assert(_G["ACT_"..c],s)) end
    i=i+1
  end
end
function get_key_map() return get_key_stat(0),get_key_stat(1),get_key_stat(2),get_key_stat(3),
  get_key_stat(4),get_key_stat(5),get_key_stat(6),get_key_stat(7),get_key_stat(8),get_key_stat(9) end
-- The package's Utsuho script records its random draws through a numeric
-- file handle. Each training game owns an independent in-memory file.
local files={}
io={open=function(n,mode)
  assert(type(n)=="number")
  if mode=="w" then files[n]="" end
  if mode=="r" and not files[n] then return nil end
  local pos=mode=="a+" and #(files[n] or "") or 0
  return {write=function(self,...) local s=table.concat({...}) files[n]=(files[n] or ""):sub(1,pos)..s pos=pos+#s end,
    flush=function() end,close=function() end,
    seek=function(self,whence,p) if whence=="set" then pos=p end return pos end,
    read=function(self) local a,b,num=files[n]:find("^%s*([%d%.eE%+%-]+)",pos+1)
      if a then pos=b return tonumber(num) end end}
end}
local hook=debug.sethook
debug=nil
local function budget() error("God AI did not yield within one original frame") end
function god_tick()
  if #threads==0 then create_thread("main") end
  local i=1
  while i<=#threads do
    local co=threads[i]
    hook(co,budget,"",2000000)
    local ok,reason=coroutine.resume(co)
    if not ok then error(reason) end
    if coroutine.status(co)=="dead" then
      if i==1 then error("God AI main terminated") end
      table.remove(threads,i)
    else i=i+1 end
  end
end
)LUA";
