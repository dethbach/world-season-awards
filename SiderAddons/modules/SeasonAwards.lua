-- SeasonAwards.lua v1.3.2 - World Season Awards: World Player of the Season, Golden Boot, Top Assists, Best Young Player, Best Goalkeeper, Best Defender, Best Midfielder, Best Defensive Midfielder (READ-ONLY in the game)
-- Reads the live player table (names, ages), the club table and the Master League match table from memory.
-- Nothing in the game is changed. Log: SiderAddons\seasonawards.txt
-- Results are kept in SiderAddons\modules\seasonawards\timeline_<number>.txt, one file per season and timeline.
-- Each file remembers the match scores it was based on, so every save finds its own results (see "timelines").
-- Window: Ctrl+F7 (our own seasonawards_ui.dll in modules\seasonawards\). Refreshes each time it is opened.
-- Works by itself: when the Master League menu shows its schedule bar, the data is checked and new results are saved.
-- The first search of the memory runs in small pieces, a few per frame, so the game does not freeze.
-- In sider.ini this module must come before common\stadiums.lua (it only listens to the same event).
-- Pop-up messages in the middle of the screen: when the nominees are out, and when the ceremony is ready.
-- By dethbach. MIT License.
-- Backup: the classic sider overlay page still works (2 / 3 / 4 = pages, F9 = refresh).
local m = { version = "1.3.2" }

local ffi = ffi or require("ffi")
local bit = bit or require("bit")

local pcall = pcall
if not pcall then
    if xpcall then
        pcall = function(f, ...)
            local a = { ... }
            return xpcall(function() return f(unpack(a)) end, function(e) return e end)
        end
    else
        pcall = function(f, ...) return true, f(...) end
    end
end

for _, def in ipairs({
    "int ReadProcessMemory(void* proc, const void* addr, void* buf, size_t n, size_t* nread);",
    "void* GetCurrentProcess(void);",
    "int seasonawards_ui_start(const char* logpath);",
    "const char* seasonawards_ui_version(void);",
    "void seasonawards_ui_set_model(const char* data, int len);",
    "int seasonawards_ui_poll_event(char* buf, int cap);",
    "int seasonawards_ui_is_open(void);",
    "void seasonawards_ui_popup(const char* data, int len);",
    "void seasonawards_ui_allow_pad(int on);",
    "int seasonawards_ui_team_name(unsigned int id, char* buf, int cap);",
}) do pcall(ffi.cdef, def) end

local K = ffi.C
local CH = 4 * 1024 * 1024
local REC, MREC, CREC = 0x17C, 596, 1680       -- player, match, club record sizes
local SQ_LIST, SQ_COUNT = 328, 1058            -- squad list and squad size inside a club record
local TOP = 15                                 -- rows in the classic overlay
local TOP_UI = 50                              -- rows in the window
local YOUNG_AGE = 21
local W_GOAL, W_ASSIST, W_PERF = 4, 3, 2      -- score weights
local NOMINEES, MIN_APPS = 30, 10
local MAX_GK, GK_PERF = 2, 0.5                 -- keepers: at most 2 nominees, performance counts half
-- Best Goalkeeper / Best Defender: points per clean sheet, per goal conceded fewer than the average of the competition,
-- performance, goals and assists; plus trophies as everywhere
-- (midfielders also get a point per win)
local ROLE = {
    gk = { cs = 3, less = 2, perf = 2, goal = 0, assist = 0, win = 0 },
    df = { cs = 2, less = 1, perf = 3, goal = 4, assist = 3, win = 0 },
    mf = { cs = 0, less = 1, perf = 4, goal = 2, assist = 3, win = 1 },
    dm = { cs = 2, less = 2, perf = 3, goal = 1, assist = 3, win = 1 },
}
-- registered position (player record, byte 7, upper half): 0 GK, 1 CB, 2 LB, 3 RB, 4 DMF, 5 CMF, 6 LMF, 7 RMF, 8 AMF, 9 LWF, 10 RWF, 11 SS, 12 CF
local POS_ROLE = { [0] = "gk", [1] = "df", [2] = "df", [3] = "df", [4] = "dm", [5] = "mf", [6] = "mf", [7] = "mf", [8] = "mf" }
local ROLE_APPS = 20                            -- matches needed; early in the season: half of the most matches anyone has played
local NOM_SHARE = 0.65                          -- nominees come out after this share of your league matches
local FRIENDLY = { [103] = true, [105] = true, [106] = true, [107] = true }   -- farewell match, pre-season tournaments
-- trophies: points for the winner. comps = every competition that belongs to it (a player gets the share of his club's
-- matches there that he played). kind "final": decided by the match of round 53; "league": by the table of all comps.
-- cal: the edition runs January-December
local FINAL_ROUND = 53
local TROPHIES = {
    { name = "Champions League", pts = 30, kind = "final", comps = { 3, 4 }, final = 4 },
    { name = "Europa League", pts = 16, kind = "final", comps = { 5, 6 }, final = 6 },
    { name = "Copa Libertadores", pts = 16, kind = "final", comps = { 9, 10 }, final = 10, cal = true },
    { name = "Asian Champions League", pts = 16, kind = "final", comps = { 15, 16 }, final = 16, cal = true },
    { name = "Club World Cup", pts = 12, kind = "final", comps = { 1 }, final = 1, cal = true },
}
do
    local function add(kind, pts, cal, list)
        for _, x in ipairs(list) do
            local c = { unpack(x, 2) }
            TROPHIES[#TROPHIES + 1] = { name = x[1], pts = pts, kind = kind, comps = c, final = c[#c], cal = cal }
        end
    end
    add("league", 24, false, { { "Premier League", 17 }, { "Serie A", 18 }, { "LaLiga", 19 }, { "Ligue 1", 20 }, { "Bundesliga", 50 } })
    add("league", 12, false, { { "Dutch league", 21 }, { "Portuguese league", 22 }, { "Belgian league", 115 }, { "Russian league", 116 },
        { "Greek league", 117 }, { "Turkish league", 118 }, { "Scottish league", 134, 135 }, { "Danish league", 147, 148 } })
    add("league", 12, true, { { "Brazilian league", 29 }, { "Argentine league", 30 }, { "Japanese league", 52 }, { "Chilean league", 67 },
        { "Chinese league", 120 }, { "Saudi league", 162 }, { "MLS", 166, 167 } })
    add("final", 8, false, { { "English cup", 23 }, { "Italian cup", 24 }, { "Spanish cup", 25 }, { "French cup", 26 }, { "Dutch cup", 27 },
        { "Portuguese cup", 28 }, { "German cup", 53 }, { "Belgian cup", 122 }, { "Russian cup", 123 }, { "Greek cup", 124 },
        { "Turkish cup", 125 }, { "Scottish cup", 137 }, { "Danish cup", 142 } })
    add("final", 8, true, { { "Brazilian cup", 31 }, { "US cup", 54 }, { "Japanese cup", 55 }, { "Argentine cup", 59 }, { "Chilean cup", 68 },
        { "Colombian cup", 126 }, { "Chinese cup", 127 }, { "Saudi cup", 164 } })
    add("final", 4, true, { { "European Super Cup", 7 }, { "English super cup", 86 }, { "Spanish super cup", 87 }, { "French super cup", 88 },
        { "Italian super cup", 89 }, { "Dutch super cup", 90 }, { "Portuguese super cup", 91 }, { "Argentine super cup", 92 },
        { "German super cup", 95 }, { "Japanese super cup", 97 }, { "Belgian super cup", 128 }, { "Russian super cup", 129 },
        { "Turkish super cup", 130 }, { "Colombian super cup", 131 }, { "Chinese super cup", 132 }, { "Saudi super cup", 165 } })
end
local HEAD_TO_HEAD = { [18] = true, [19] = true }     -- level on points: Serie A (checked in the game) and LaLiga (assumed)
local BIG_FINALS = { [4] = true, [6] = true, [10] = true, [16] = true }        -- the ceremony waits for these finals
local DATA_DIR = ""                                -- modules\seasonawards\ (set in init)

local ctx_ref, proc, nread, buf
local busy, status = false, "Open this page with a Master League loaded"
local T = nil                -- found tables { pf, pc, mf, mc, cf, cc }
local NAMES, AGE, POS = {}, {}, {}    -- pid -> name / age / registered position
-- age = year - year of birth in this game. These players tell us which year the ages in the table belong to
local BORN = { [162114] = 2007, [165696] = 2007, [157339] = 2006, [158740] = 2005, [141578] = 2005, [147235] = 2004, [159320] = 2004,
    [137924] = 2003, [138000] = 2003, [132933] = 2003, [133157] = 2002, [138156] = 2002, [126689] = 2001, [127544] = 2001, [133543] = 2000 }
local AGE_YEAR = nil         -- the year the ages belong to
local WAITFRAMES = 0
local WAITNAMES = false       -- the team list is still being read
local CLUBNAME = {}          -- match club index -> name
local DATA = nil             -- { list, season, latest }
local MAIN = {}              -- pid -> main club index this season
local CAL = false            -- true: your league runs January-December (MLS, J-League...), false: July-June
local MCACHE = {}            -- match number -> { match, sig, rows sig }: finished matches are worked out only once
local FIRSTNAME = {}          -- pid -> name in the original database
local TEAM_OF, NAMETEAM = {}, {}   -- pid -> team id; club name -> team id, also for clubs without matches this season
local TEAMID = {}             -- match club index -> team id (names of the badge pictures)
local HEADPIC = false         -- the header can show a badge (dll v0.11 or newer)
local PAD = false             -- the window can be opened with the controller (dll v0.16 or newer)
local PITCH = false           -- the window can draw a team on a pitch (dll v0.23 or newer)
local PICS = false            -- the window can show pictures (dll v0.10 or newer)
local MY_TEAM = nil           -- team id of your club: the club that plays in every match on the schedule bar
local USER_CLUB = nil        -- the club you manage (from the matches you played)
local page = 1
local last_draw = 0
local UI, evbuf = nil, nil

-- helpers ------------------------------------------------------------------
local function log(s)
    local f = io.open(ctx_ref.sider_dir .. "seasonawards.txt", "a")
    if f then f:write(s, "\n"); f:close() end
end
local function hx(a) return string.format("0x%X", a) end
local function rd(addr, n)
    local out = ffi.new("uint8_t[?]", n)
    if K.ReadProcessMemory(proc, ffi.cast("void*", addr), out, n, nread) ~= 0 and tonumber(nread[0]) == n then
        return out
    end
end
-- the same, into a buffer that is used again next time (key = one buffer per purpose): leaves no garbage behind
local BUFS = {}
local OWN = {}          -- address ranges of our own copies: the memory search must never take them for the game's tables
local function own_range(b, n)
    local a = tonumber(ffi.cast("uintptr_t", ffi.cast("uint8_t*", b)))
    OWN[#OWN + 1] = { a, a + n }
end
local function is_own(a)
    for _, x in ipairs(OWN) do if a >= x[1] and a < x[2] then return true end end
    return false
end
local function rd_keep(key, addr, n)
    local e = BUFS[key]
    if not e or e.size < n then
        BUFS[key] = nil
        e = { size = n + math.floor(n / 10), b = nil }
        e.b = ffi.new("uint8_t[?]", e.size)
        BUFS[key] = e
        own_range(e.b, e.size)
    end
    if K.ReadProcessMemory(proc, ffi.cast("void*", addr), e.b, n, nread) ~= 0 and tonumber(nread[0]) == n then return e.b end
end
local function u32(b, o) return ffi.cast("uint32_t*", b + o)[0] end
local function cstr(p, n) return (ffi.string(p, n):match("^[^%z]*")) end

local function regions()
    local list, a, mbi = {}, 0x10000, ffi.new("struct _MEMORY_BASIC_INFORMATION")
    local loops = 0
    while a < 0x7FFFFFFF0000 and loops < 200000 do
        loops = loops + 1
        if K.VirtualQuery(ffi.cast("void*", a), mbi, ffi.sizeof(mbi)) == 0 then break end
        local base = tonumber(ffi.cast("uintptr_t", mbi.BaseAddress))
        local size = tonumber(mbi.RegionSize)
        local pr = mbi.Protect
        if mbi.State == 0x1000 and mbi.Type == 0x20000
           and bit.band(pr, 0x701) == 0 and bit.band(pr, 0x44) ~= 0 and size <= 0x40000000 then
            list[#list + 1] = { base, size }
        end
        local nxt = base + size
        if nxt < a + 0x10000 then nxt = a + 0x10000 end
        a = nxt
    end
    return list
end

-- memory search in pieces: scan_step reads a few chunks and returns true when everything has been read
local SC = 1024 * 1024
local function scan_new(pats, onhit)
    local sc = { pats = pats, onhit = onhit, regs = regions(), r = 1, off = 0, total = 0, done = 0 }
    for _, x in ipairs(sc.regs) do sc.total = sc.total + x[2] end
    return sc
end
local function scan_step(sc, chunks)
    while chunks > 0 do
        local r = sc.regs[sc.r]
        if not r then return true end
        local base, size, off = r[1], r[2], sc.off
        local n = math.min(SC, size - off)
        if K.ReadProcessMemory(proc, ffi.cast("void*", base + off), buf, n, nread) ~= 0 then
            local s = ffi.string(buf, nread[0])
            for pi, p in ipairs(sc.pats) do
                local i = 1
                while true do
                    local f = string.find(s, p, i, true)
                    if not f then break end
                    sc.onhit(pi, base + off + f - 1, s, f)
                    i = f + 1
                end
            end
        end
        if n < SC then
            sc.r, sc.off = sc.r + 1, 0
            sc.done = sc.done + size
        else
            sc.off = off + SC - 64
        end
        -- small regions cost little: count them by size
        chunks = chunks - math.max(n / SC, 0.02)
    end
    return false
end

local function walk(start, step, ok, cap)
    local first, n = start, 1
    while n < cap and ok(first - step) do first = first - step; n = n + 1 end
    local last = start
    while n < cap and ok(last + step) do last = last + step; n = n + 1 end
    return first, n
end

local function player_ok(a)
    local b = rd_keep("rec", a, REC)
    if not b then return false end
    local pid = u32(b, 0x30)
    return pid > 0 and pid < 0x1000000 and b[0x38] >= 0x20
end
local function club_ok(a)
    local b = rd_keep("rec", a, CREC)
    return b ~= nil and b[0] >= 0x20 and b[SQ_COUNT] <= 60
end
-- the players of the career itself (new names, reborn players): free agents are marked there, and the clubs come right behind it.
-- In the original database nobody is marked, and copies made by other modules have no clubs behind them
local CLUBS_AT = 0xADF4C0
local function has_clubs(a)
    for k = 0, 9 do if not club_ok(a + CLUBS_AT + k * CREC) then return false end end
    return true
end
local function live_ok(a)
    if not player_ok(a) or not has_clubs(a) then return false end
    local free = 0
    for i = 0, 26450, 50 do
        local b = rd_keep("rec", a + i * REC + 0x13C, 1)
        if b and bit.band(b[0], 15) == 2 then free = free + 1 end
    end
    return free >= 20
end
local function date_ok(a)
    local b = rd_keep("rec", a, 8)
    if not b then return false end
    local x = u32(b, 4)
    local y, mo, d = bit.band(x, 0xFFFF), bit.band(bit.rshift(x, 16), 0xFF), bit.rshift(x, 24)
    return y >= 0x7E0 and y <= 0x800 and mo >= 1 and mo <= 12 and d >= 1 and d <= 31
end
-- the match table has holes: a deleted match leaves an empty record, and hundreds of them can lie side by side.
-- Behind a hole at least two records in a row have to be matches. start itself can be an empty one
local HOLE = 3000
local function walk_matches(start)
    local function far(step)
        local at, last, miss, n = start, nil, 0, 0
        if date_ok(at) then last = at end
        while miss < HOLE and n < 30000 do
            at, n = at + step, n + 1
            if date_ok(at) and (miss == 0 or date_ok(at + step)) then last, miss = at, 0 else miss = miss + 1 end
        end
        return last
    end
    for i = 0, HOLE do                                          -- the first one that is there
        if date_ok(start + i * MREC) then start = start + i * MREC; break end
        if i == HOLE then return start, 0 end
    end
    local a, b = far(-MREC), far(MREC)
    return a, (b - a) / MREC + 1
end
local function in_ranges(R, a)
    for _, r in ipairs(R) do if a >= r[1] and a < r[2] then return true end end
    return false
end

-- find the three tables ----------------------------------------------------
-- smaller finds are leftovers: our 1 MB reading pieces can hold at most 1759 matches, 2759 players and 624 clubs
local MIN_M, MIN_P, MIN_C = 1800, 5000, 630
local ENTRIES = {}      -- the matches on the schedule bar: { competition, round }

-- how many of the coming matches on the schedule bar are still to be played in this table?
local function bar_fits(first, n)
    local b = #ENTRIES > 0 and rd_keep("matches", first, n * MREC)
    if not b then return 0 end
    local fits = 0
    for e = 2, #ENTRIES do
        local tid, round = ENTRIES[e][1], ENTRIES[e][2]
        for i = 0, n - 1 do
            local w0 = u32(b, i * MREC)
            if bit.band(w0, 0xFF) == tid and bit.band(bit.rshift(w0, 16), 0xFF) == round and bit.band(w0, 0x40000000) == 0 then
                fits = fits + 1
                break
            end
        end
    end
    return fits
end

local function search_new()
    local pats, kind = {}, {}
    for _, s in ipairs({ "Lamine Yamal\0", "Kylian Mbapp", "Erling Haaland\0" }) do
        pats[#pats + 1] = s; kind[#pats] = "p"
    end
    for _, s in ipairs({ "FC Barcelona\0", "Real Madrid CF\0" }) do
        pats[#pats + 1] = s; kind[#pats] = "c"
    end
    for y = 2024, 2036 do
        pats[#pats + 1] = string.char(y % 256, math.floor(y / 256)); kind[#pats] = "m"
    end
    local best, cands = {}, {}
    local R = { p = {}, c = {}, m = {} }
    local sc = scan_new(pats, function(pi, addr, s, f)
        if is_own(addr) then return end
        local k = kind[pi]
        if k == "p" then
            local rec = addr - 0x38
            if in_ranges(R.p, rec) or not player_ok(rec) then return end
            local first, n = walk(rec, REC, player_ok, 80000)
            R.p[#R.p + 1] = { first, first + n * REC }
            if n > MIN_P and live_ok(first) then best.live = { first, n } end
            if n > MIN_P then
                local real = has_clubs(first)           -- other modules can have copies in memory: only without anything better
                if not best.p or real and not best.p[3] or real == best.p[3] and n > best.p[2] then best.p = { first, n, real } end
            end
        elseif k == "c" then
            if in_ranges(R.c, addr) or not club_ok(addr) or not club_ok(addr + CREC) then return end
            local first, n = walk(addr, CREC, club_ok, 6000)
            R.c[#R.c + 1] = { first, first + n * CREC }
            if n > MIN_C and (not best.c or n > best.c[2]) then best.c = { first, n } end
        else
            if addr % 4 ~= 0 then return end
            local mo, d = s:byte(f + 2), s:byte(f + 3)
            if not mo or mo < 1 or mo > 12 or not d or d < 1 or d > 31 then return end
            local h = addr - 4
            if in_ranges(R.m, h) then return end
            if not (date_ok(h + MREC) or date_ok(h - MREC)) then return end
            local first, n = walk_matches(h)
            R.m[#R.m + 1] = { first, first + n * MREC }
            if n > MIN_M then cands[#cands + 1] = { first, n } end
        end
    end)
    sc.best, sc.cands = best, cands
    return sc
end

local function search_result(sc)
    MCACHE = {}
    local best = sc.best
    -- the game can leave the table of the career before in memory: take the one that fits the schedule bar
    local bf = -1
    for _, c in ipairs(sc.cands) do
        local f = bar_fits(c[1], c[2])
        log(string.format("match table %s: %d matches, fits the schedule bar %d of %d", hx(c[1]), c[2], f, math.max(#ENTRIES - 1, 0)))
        if f > bf or (f == bf and c[2] > best.m[2]) then best.m, bf = c, f end
    end
    if not best.p or not best.m then return nil end
    local t = { pf = best.p[1], pc = best.p[2], mf = best.m[1], mc = best.m[2] }
    if best.c then t.cf, t.cc = best.c[1], best.c[2] end
    if best.live then t.lf, t.lc = best.live[1], best.live[2] end
    log(string.format("players: %s, %d | matches: %s, %d | clubs: %s, %d", hx(t.pf), t.pc, hx(t.mf), t.mc,
        t.cf and hx(t.cf) or "-", t.cc or 0))
    log(string.format("players of the career: %s, %d", t.lf and hx(t.lf) or "-", t.lc or 0))
    return t
end

-- read data ----------------------------------------------------------------
local function age_year(ages)           -- the year that the ages of a table belong to
    local votes, year = {}, nil
    for pid, born in pairs(BORN) do
        if ages[pid] then
            local y = born + ages[pid]
            votes[y] = (votes[y] or 0) + 1
            if votes[y] >= 5 and votes[y] > (votes[year] or 0) then year = y end
        end
    end
    return year
end
local function load_names(t)
    NAMES, AGE, POS = {}, {}, {}
    local function read(key, from, count)
        local b = rd_keep(key, from, count * REC)
        if not b then return nil end
        local ages = {}
        for i = 0, count - 1 do
            local o = i * REC
            local pid = u32(b, o + 0x30)
            if pid > 0 and pid < 0x1000000 and b[o + 0x38] >= 0x20 then
                NAMES[pid] = cstr(b + o + 0x38, 46)
                ages[pid] = bit.band(b[o + 0x1C], 63)
                POS[pid] = bit.rshift(b[o + 7], 4)
                if key == "career" and bit.band(b[o + 0x13C], 15) == 0 then TEAM_OF[pid] = bit.rshift(u32(b, o + 0x164), 14) end
            end
        end
        return ages
    end
    local old = read("players", t.pf, t.pc)
    if not old then return false end
    AGE, AGE_YEAR = old, age_year(old)
    FIRSTNAME, TEAM_OF = {}, {}
    for pid, n in pairs(NAMES) do FIRSTNAME[pid] = n end
    -- the career knows better: new names, and players who started again at 16
    local new = t.lf and read("career", t.lf, t.lc)
    if new then
        local year = age_year(new)
        local add = year and AGE_YEAR and year - AGE_YEAR or 0
        for pid, a in pairs(old) do if not new[pid] then new[pid] = a + add end end
        AGE, AGE_YEAR = new, year
    end
    return true
end

-- the photo belongs to the player of the original database. Somebody else with the same player id (a reborn player with a new
-- name, from any regen mod) gets no photo: 0. Old results keep the photo of the player who won
local function photo(pid, name)
    local first = pid and FIRSTNAME[pid]
    return pid and (not first or first == name) and pid or 0
end
local function daynum(k)      -- date key -> day count
    return math.floor(os.time({ year = math.floor(k / 10000), month = math.floor(k / 100) % 100, day = k % 100, hour = 12 }) / 86400)
end
local function season_of(k)
    local y, mo = math.floor(k / 10000), math.floor(k / 100) % 100
    if CAL then return y end
    return mo >= 7 and y or y - 1
end

-- competitions with at least 10 matches of your club are league parts (MLS has one competition per half year)
local function league_parts(list, season)
    local cnt, bt, bn = {}, nil, 0
    for _, mt in ipairs(list) do
        if not mt.friendly and (not season or mt.season == season) and (mt.home == USER_CLUB or mt.away == USER_CLUB) then
            cnt[mt.tid] = (cnt[mt.tid] or 0) + 1
        end
    end
    for tid, n in pairs(cnt) do if n > bn then bt, bn = tid, n end end
    local parts = {}
    for tid, n in pairs(cnt) do if tid == bt or n >= 10 then parts[tid] = true end end
    return parts
end

-- does your league run January-December? Looks at the summer / winter break between its matches
local function calendar_league(list)
    if not USER_CLUB then return false end
    local parts, keys = league_parts(list), {}
    for _, mt in ipairs(list) do
        if parts[mt.tid] and (mt.home == USER_CLUB or mt.away == USER_CLUB) then keys[#keys + 1] = mt.key end
    end
    if #keys < 10 then return false end
    table.sort(keys)
    local start = keys[1]
    for i = 2, #keys do
        if daynum(keys[i]) - daynum(keys[i - 1]) >= 60 then start = keys[i] end
    end
    return math.floor(start / 100) % 100 <= 5
end

-- one number for a played match (date, competition, clubs, score); its sum over many matches identifies a timeline
local function match_sig(w)
    local h = bit.band(w[0], 0xFF)
    h = (h * 65599 + w[1]) % 2147483647
    h = (h * 65599 + bit.band(w[4], 0xFFF)) % 2147483647
    h = (h * 65599 + bit.band(w[5], 0xFFF)) % 2147483647
    h = (h * 65599 + w[6]) % 2147483647
    h = (h * 65599 + w[7]) % 2147483647
    return h
end
-- one number for all player rows of a match
local function rows_sig(w)
    local h = 0
    for k = 8, 147 do h = (h * 31 + w[k]) % 2147483647 end
    return h
end
local function load_matches(t)
    local b = rd_keep("matches", t.mf, t.mc * MREC)
    if not b then return nil end
    local list, latest, first, open_finals = {}, 0, nil, {}
    local my_index = nil
    local user_cnt = {}
    for i = 0, t.mc - 1 do
        local w = ffi.cast("uint32_t*", b + i * MREC)
        local x1 = w[1]
        local y, mo, d = bit.band(x1, 0xFFFF), bit.band(bit.rshift(x1, 16), 0xFF), bit.rshift(x1, 24)
        local home, away = bit.band(w[4], 0xFFF), bit.band(w[5], 0xFFF)
        if y < 0x7E0 or y > 0x800 or mo < 1 or mo > 12 or d < 1 or d > 31 then       -- a hole
        elseif home ~= 0xFFF and away ~= 0xFFF then
            TEAMID[home], TEAMID[away] = bit.rshift(w[4], 14), bit.rshift(w[5], 14)
            if MY_TEAM and not my_index then                    -- club reference = team id * 16384 + club index
                if bit.rshift(w[4], 14) == MY_TEAM then my_index = home
                elseif bit.rshift(w[5], 14) == MY_TEAM then my_index = away end
            end
            local s1, s2 = match_sig(w), rows_sig(w)
            local c = MCACHE[i]
            if not c or c.s1 ~= s1 or c.s2 ~= s2 then
                local rows, subs, nr = {}, false, 0
                local sum, sq, n = 0, 0, 0
                for k = 8, 144, 4 do
                    local pid, ga, x3 = w[k + 1], w[k + 2], w[k + 3]
                    local b2 = bit.band(bit.rshift(x3, 16), 0xFF)
                    if bit.rshift(x3, 24) == 0 and b2 >= 0x40 and b2 <= 0xA0 and NAMES[pid] then
                        local g, a = bit.band(ga, 0xFF), bit.band(bit.rshift(ga, 8), 0xFF)
                        if g < 10 and a < 10 then
                            local slot = (k - 8) / 4           -- home slots 0-16, away 17-33 (played and simulated); 0 and 17 = keeper
                            local r = 0.2 * bit.band(bit.rshift(x3, 8), 0x3F) + (bit.band(x3, 0x80) ~= 0 and 0.1 or 0)
                            nr = nr + 1
                            rows[nr] = { pid, slot < 17 and home or away, g, a, r, 0, slot == 0 or slot == 17, slot % 17 }
                            if r > 0 then sum = sum + r; sq = sq + r * r; n = n + 1 end
                            if b2 < 0x50 then subs = true end   -- substitutions are only recorded in matches you play
                        end
                    end
                end
                -- performance: rating compared with this match's average and spread
                local mean = n > 0 and sum / n or 0
                local sd = n > 1 and math.sqrt(math.max(sq / n - mean * mean, 0)) or 0
                if sd < 0.3 then sd = 0.3 end
                for j = 1, nr do local x = rows[j]; if x[5] > 0 then x[6] = (x[5] - mean) / sd end end
                local tid = bit.band(w[0], 0xFF)
                c = { s1 = s1, s2 = s2, subs = subs,
                      mt = { key = y * 10000 + mo * 100 + d, rows = rows, tid = tid, sig = nr > 0 and s1 or nil,
                             friendly = FRIENDLY[tid], home = home, away = away,
                             round = bit.band(bit.rshift(w[0], 16), 0xFF),
                             -- normal time + extra time, then penalties
                             hg = bit.band(w[6], 0xFF) + bit.band(bit.rshift(w[6], 8), 0xFF), hp = bit.band(bit.rshift(w[6], 16), 0xFF),
                             ag = bit.rshift(w[6], 24) + bit.band(w[7], 0xFF), ap = bit.band(bit.rshift(w[7], 8), 0xFF) } }
                MCACHE[i] = c
            end
            local mt = c.mt
            if c.subs then
                user_cnt[home] = (user_cnt[home] or 0) + 1
                user_cnt[away] = (user_cnt[away] or 0) + 1
            end
            if mt.sig and mt.key > latest then latest = mt.key end
            if not first or mt.key < first then first = mt.key end
            list[#list + 1] = mt
        elseif BIG_FINALS[bit.band(w[0], 0xFF)] and bit.band(bit.rshift(w[0], 16), 0xFF) == FINAL_ROUND then
            open_finals[#open_finals + 1] = y * 10000 + mo * 100 + d        -- a big final whose teams are not known yet
        end
    end
    if latest == 0 then latest = first end      -- new career, nothing played yet: use the first fixture date
    if not latest then return nil end
    -- your club = the one on the schedule bar (known at once after a move);
    -- without it: the club in most of the matches you played yourself
    USER_CLUB = my_index
    if not USER_CLUB then
        local bn = 0
        for ci, n in pairs(user_cnt) do if n > bn then USER_CLUB, bn = ci, n end end
    end
    CAL = calendar_league(list)
    for _, mt in ipairs(list) do mt.season = season_of(mt.key) end
    return { list = list, open_finals = open_finals, latest = latest, season = season_of(latest) }
end

-- each player's club = the club of his latest match this season (friendlies do not count)
local function main_clubs()
    -- a national team: none of its players belongs to it. It never counts as somebody's club, unless he has no other
    local seen, own, all = {}, {}, {}
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and not mt.friendly then
            for _, r in ipairs(mt.rows) do
                local k = r[2] * 1048576 + r[1]
                local team = TEAM_OF[r[1]]
                if team and not seen[k] then
                    seen[k] = true
                    all[r[2]] = (all[r[2]] or 0) + 1
                    if team == TEAMID[r[2]] then own[r[2]] = (own[r[2]] or 0) + 1 end
                end
            end
        end
    end
    local main, when, country = {}, {}, {}
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and not mt.friendly then
            for _, r in ipairs(mt.rows) do
                local pid, nation = r[1], (all[r[2]] or 0) >= 8 and not own[r[2]]
                if not main[pid] or country[pid] and not nation or country[pid] == nation and mt.key > when[pid] then
                    main[pid], when[pid], country[pid] = r[2], mt.key, nation
                end
            end
        end
    end
    return main
end

-- club names: each club record's squad votes for the match club index its players play for
local function load_club_names(t, main)
    CLUBNAME, NAMETEAM = {}, {}
    local most = {}                            -- the squad with the most votes names a club
    if not t.cf then return end
    local b = rd_keep("clubs", t.cf, t.cc * CREC)
    if not b then return end
    for k = 0, t.cc - 1 do
        local o = k * CREC
        local n = b[o + SQ_COUNT]
        if n > 0 and n <= 60 then
            local votes, total = {}, 0
            local teams, tb = {}, nil
            for j = 0, n - 1 do
                local pid = u32(b, o + SQ_LIST + 8 * j + 4)
                local tm = TEAM_OF[pid]
                if tm then teams[tm] = (teams[tm] or 0) + 1; if not tb or teams[tm] > teams[tb] then tb = tm end end
                local ci = main[pid]
                if ci then votes[ci] = (votes[ci] or 0) + 1; total = total + 1 end
            end
            if tb and teams[tb] >= 5 and teams[tb] >= n * 0.5 then
                local nm = cstr(b + o, 48)
                if not NAMETEAM[nm] then NAMETEAM[nm] = tb end
            end
            local bc, bn = nil, 0
            for ci, v in pairs(votes) do if v > bn then bc, bn = ci, v end end
            if bc and bn >= 3 and bn >= total * 0.5 and bn > (most[bc] or 0) then
                local nm = cstr(b + o, 48)
                if nm ~= "" then CLUBNAME[bc], most[bc] = nm, bn end
            end
        end
    end
    -- clubs without matches yet (a new season): the name comes from the game's own team list, by team id
    WAITNAMES = false
    if not PITCH then return end
    for ci, id in pairs(TEAMID) do
        if not CLUBNAME[ci] then
            local n = UI.seasonawards_ui_team_name(id, evbuf, 256)
            if n > 0 then CLUBNAME[ci] = ffi.string(evbuf, n) elseif n < 0 then WAITNAMES = true; break end      -- < 0: still reading
        end
    end
end

local function club_name(ci)
    return ci and (CLUBNAME[ci] or ("club " .. ci)) or "-"
end

-- the match table is still there (its first match can be a deleted one now)
local function matches_ok()
    for i = 0, HOLE do if date_ok(T.mf + i * MREC) then return true end end
    return false
end
local function tables_ok() return T ~= nil and player_ok(T.pf) and matches_ok() and (not T.lf or live_ok(T.lf)) end

m.NONE = "No career found. Load a Master League, then press F9"
local function refresh()
    proc = proc or K.GetCurrentProcess()
    nread = nread or ffi.new("size_t[1]")
    buf = buf or ffi.new("uint8_t[?]", CH)
    local t0 = os.clock()
    if not tables_ok() then status = m.NONE; return
    else
        local first, n = walk_matches(T.mf)
        if first ~= T.mf then MCACHE = {} end                   -- other row numbers
        T.mf, T.mc = first, n
    end
    if not load_names(T) then status = "Could not read the player table"; log(status); return end
    DATA = load_matches(T)
    if not DATA then status = "Could not read the match table"; log(status); return end
    MAIN = main_clubs()
    load_club_names(T, MAIN)
    local played = 0
    for _, mt in ipairs(DATA.list) do if #mt.rows > 0 then played = played + 1 end end
    status = string.format("%d of %d matches played", played, #DATA.list)
end

-- calendar report -----------------------------------------------------------
local trophies          -- defined below

local function do_refresh()
    if busy then return end
    busy = true
    local ok, err = pcall(refresh)
    if not ok then status = "error: " .. tostring(err); log("ERROR: " .. tostring(err)) end
    busy = false
end

-- trophies -----------------------------------------------------------------
-- winner of a final (one match, or two legs)
local function final_winner(ms)
    if #ms == 1 then
        local a = ms[1]
        if a.hg ~= a.ag then return a.hg > a.ag and a.home or a.away end
        if a.hp ~= a.ap then return a.hp > a.ap and a.home or a.away end
    elseif #ms == 2 and ms[1].home == ms[2].away and ms[1].away == ms[2].home then
        local a, b = ms[1], ms[2]
        local x, y = a.hg + b.ag, a.ag + b.hg
        if x ~= y then return x > y and a.home or a.away end
        if b.hp ~= b.ap then return b.hp > b.ap and b.home or b.away end
        if a.ag ~= b.ag then return a.ag > b.ag and a.away or b.away end         -- away goals
    end
    return nil
end

-- first of a league table: points, (head-to-head,) goal difference, goals scored (level = level on points at the top)
local function table_winner(ms, h2h)
    local t, list = {}, {}
    local function row(ci)
        local x = t[ci]
        if not x then x = { ci = ci, p = 0, gd = 0, gf = 0 }; t[ci] = x; list[#list + 1] = x end
        return x
    end
    for _, mt in ipairs(ms) do
        local h, a = row(mt.home), row(mt.away)
        h.gd, a.gd = h.gd + mt.hg - mt.ag, a.gd + mt.ag - mt.hg
        h.gf, a.gf = h.gf + mt.hg, a.gf + mt.ag
        if mt.hg > mt.ag then h.p = h.p + 3 elseif mt.hg < mt.ag then a.p = a.p + 3 else h.p = h.p + 1; a.p = a.p + 1 end
    end
    for _, x in ipairs(list) do x.hp, x.hd = 0, 0 end
    if h2h then                                                 -- only the matches between clubs with the same points
        for _, mt in ipairs(ms) do
            local h, a = t[mt.home], t[mt.away]
            if h.p == a.p then
                h.hd, a.hd = h.hd + mt.hg - mt.ag, a.hd + mt.ag - mt.hg
                if mt.hg > mt.ag then h.hp = h.hp + 3 elseif mt.hg < mt.ag then a.hp = a.hp + 3 else h.hp = h.hp + 1; a.hp = a.hp + 1 end
            end
        end
    end
    table.sort(list, function(x, z)
        if x.p ~= z.p then return x.p > z.p end
        if x.hp ~= z.hp then return x.hp > z.hp end
        if x.hd ~= z.hd then return x.hd > z.hd end
        if x.gd ~= z.gd then return x.gd > z.gd end
        if x.gf ~= z.gf then return x.gf > z.gf end
        return x.ci < z.ci
    end)
    return list[1] and list[1].ci, list[2] ~= nil and list[1].p == list[2].p, list
end

-- all trophies decided in the current award season: { name, pts, club, on, matches = the club's matches, level }
function trophies()
    if DATA.trophies then return DATA.trophies end
    local by = {}
    for _, mt in ipairs(DATA.list) do
        local t = by[mt.tid]
        if not t then t = {}; by[mt.tid] = t end
        t[#t + 1] = mt
    end
    local out = {}
    for _, T1 in ipairs(TROPHIES) do
        -- split into editions
        local eds, complete = {}, true
        for _, tid in ipairs(T1.comps) do
            if not by[tid] then complete = T1.kind == "final" and tid ~= T1.final end
            for _, mt in ipairs(by[tid] or {}) do
                local y, mo = math.floor(mt.key / 10000), math.floor(mt.key / 100) % 100
                local id = (T1.cal or mo >= 7) and y or y - 1
                local e = eds[id]
                if not e then e = { all = {}, fin = {}, seen = {}, open = 0, last = 0 }; eds[id] = e end
                e.all[#e.all + 1] = mt
                e.seen[tid] = true
                if #mt.rows == 0 then e.open = e.open + 1 end
                if mt.key > e.last then e.last = mt.key end
                if tid == T1.final and mt.round == FINAL_ROUND then e.fin[#e.fin + 1] = mt end
            end
        end
        for _, e in pairs(eds) do
            local club, on, level = nil, nil, false
            if T1.kind == "final" then
                table.sort(e.fin, function(x, z) return x.key < z.key end)
                local played = #e.fin > 0 and #e.fin <= 2
                for _, mt in ipairs(e.fin) do if #mt.rows == 0 then played = false end end
                if played then club, on = final_winner(e.fin), e.fin[#e.fin].key end
            else
                local all_parts = complete
                for _, tid in ipairs(T1.comps) do if not e.seen[tid] then all_parts = false end end
                if all_parts and e.open == 0 and #e.all >= 100 then club, level = table_winner(e.all, HEAD_TO_HEAD[T1.final]); on = e.last end
            end
            if club and season_of(on) == DATA.season then
                local ms = {}
                for _, mt in ipairs(e.all) do
                    if #mt.rows > 0 and (mt.home == club or mt.away == club) then ms[#ms + 1] = mt end
                end
                out[#out + 1] = { name = T1.name, pts = T1.pts, club = club, on = on, matches = ms, level = level }
            end
        end
    end
    table.sort(out, function(x, z) if x.pts ~= z.pts then return x.pts > z.pts end return x.name < z.name end)
    DATA.trophies = out
    return out
end

-- rankings -----------------------------------------------------------------
-- A club of MLS plays 58 league matches a year, one of the Premier League 38: more matches, more points. So a match of a league
-- with more than 38 matches counts 38 / matches in the points (World Player, Best Young Player). Goals and assists stay as they are
local FAIR = { MAX = 38, half = { [166] = 167, [167] = 166, [168] = 169, [169] = 168 } }    -- half: leagues with a competition for every half year
function FAIR.factors()
    if DATA.fair then return DATA.fair end
    local n, clubs, seen, len, out = {}, {}, {}, {}, {}
    for _, mt in ipairs(DATA.list) do                       -- all fixtures, played or not, by edition (European and calendar year)
        if not mt.friendly then
            local y, mo = math.floor(mt.key / 10000), math.floor(mt.key / 100) % 100
            local k = mt.tid * 10000 + ((FAIR.cal[mt.tid] or mo >= 7) and y or y - 1)
            n[k] = (n[k] or 0) + 1
            for _, c in ipairs({ mt.home, mt.away }) do
                local q = k * 4096 + c
                if not seen[q] then seen[q] = true; clubs[k] = (clubs[k] or 0) + 1 end
            end
        end
    end
    for k, v in pairs(n) do
        local tid, l = math.floor(k / 10000), 2 * v / clubs[k]
        if l > (len[tid] or 0) then len[tid] = l end
    end
    for tid, l in pairs(len) do
        if l >= 15 then                                     -- a league: cups and group stages are shorter
            local half = FAIR.half[tid]
            if half then l = l + (len[half] or l) end
            if l > FAIR.MAX + 0.5 then out[tid] = FAIR.MAX / l end
        end
    end
    DATA.fair = out
    return out
end
FAIR.cal = { [163] = true, [166] = true, [167] = true, [168] = true, [169] = true }
for _, T1 in ipairs(TROPHIES) do if T1.cal and T1.kind == "league" then for _, tid in ipairs(T1.comps) do FAIR.cal[tid] = true end end end

local function aggregate()
    local P, cg, cn = {}, {}, {}
    for _, mt in ipairs(DATA.list) do                       -- average goals of a team per match, for every competition
        if mt.season == DATA.season and not mt.friendly and #mt.rows > 0 then
            cg[mt.tid], cn[mt.tid] = (cg[mt.tid] or 0) + mt.hg + mt.ag, (cn[mt.tid] or 0) + 2
        end
    end
    local fair = FAIR.factors()
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and not mt.friendly and #mt.rows > 0 then
            local f = fair[mt.tid] or 1
            local avg = cg[mt.tid] / cn[mt.tid]
            for _, r in ipairs(mt.rows) do
                local x = P[r[1]]
                if not x then
                    x = { pid = r[1], g = 0, a = 0, app = 0, rs = 0, rn = 0, perf = 0, gkn = 0, cs = 0, con = 0, less = 0, win = 0, pts = 0, pperf = 0 }
                    P[r[1]] = x
                end
                local against = r[2] == mt.home and mt.ag or mt.hg
                if against == 0 then x.cs = x.cs + 1 end
                x.con = x.con + against
                x.less = x.less + avg - against
                if (r[2] == mt.home and mt.hg or mt.ag) > against then x.win = x.win + 1 end
                x.g = x.g + r[3]; x.a = x.a + r[4]; x.app = x.app + 1
                x.pts = x.pts + f * (W_GOAL * r[3] + W_ASSIST * r[4])
                if r[7] then x.gkn = x.gkn + 1 end
                if r[5] > 0 then x.rs = x.rs + r[5]; x.rn = x.rn + 1; x.perf = x.perf + r[6]; x.pperf = x.pperf + f * r[6] end
            end
        end
    end
    for _, t in ipairs(trophies()) do
        local apps = {}
        for _, mt in ipairs(t.matches) do
            for _, r in ipairs(mt.rows) do if r[2] == t.club then apps[r[1]] = (apps[r[1]] or 0) + 1 end end
        end
        for pid, n in pairs(apps) do
            local x = P[pid]
            if x then
                x.tr = (x.tr or 0) + t.pts * n / #t.matches
                x.trn = x.trn and (x.trn .. ", " .. t.name) or t.name
            end
        end
    end
    local list = {}
    for _, x in pairs(P) do
        x.tr = x.tr or 0
        x.avg = x.rn > 0 and x.rs / x.rn or 0
        x.gk = x.gkn * 2 > x.app
        x.role = POS_ROLE[POS[x.pid]]
        local w = ROLE[x.role]
        if w then
            x.rscore = w.cs * x.cs + w.less * x.less + w.perf * x.perf + w.goal * x.g + w.assist * x.a + w.win * x.win + x.tr
        end
        x.score = x.pts + W_PERF * (x.gk and GK_PERF or 1) * x.pperf + x.tr
        list[#list + 1] = x
    end
    return list
end

-- the rankings, sorted; by = the four awards per position
-- The ages belong to one year (AGE_YEAR): the career's own table counts on at new year, the original database never does.
-- So the years between are added or taken off. year = nil: the year the season started, so nobody drops out of
-- Best Young Player at new year
local function age_in(pid, year)
    local a = AGE[pid]
    if not a then return nil end
    return AGE_YEAR and a + (year or DATA.season) - AGE_YEAR or a
end
local function season_age(pid) return age_in(pid) end

local function rankings()
    local all = aggregate()
    local gb, as, yg, by = {}, {}, {}, { gk = {}, df = {}, mf = {}, dm = {} }
    local most = 0
    for _, x in ipairs(all) do if x.rscore and x.app > most then most = x.app end end
    local need = math.max(1, math.min(ROLE_APPS, math.ceil(most / 2)))
    for _, x in ipairs(all) do
        if x.rscore and x.app >= need then local t = by[x.role]; t[#t + 1] = x end
        if x.g > 0 then gb[#gb + 1] = x end
        if x.a > 0 then as[#as + 1] = x end
        if (season_age(x.pid) or 99) <= YOUNG_AGE then yg[#yg + 1] = x end
    end
    table.sort(gb, function(x, z)
        if x.g ~= z.g then return x.g > z.g end
        if x.app ~= z.app then return x.app < z.app end
        return x.a > z.a
    end)
    table.sort(as, function(x, z)
        if x.a ~= z.a then return x.a > z.a end
        if x.app ~= z.app then return x.app < z.app end
        return x.g > z.g
    end)
    table.sort(yg, function(x, z) return x.score > z.score end)
    local function by_role(x, z)
        if x.rscore ~= z.rscore then return x.rscore > z.rscore end
        return x.pid < z.pid
    end
    for _, t in pairs(by) do table.sort(t, by_role) end
    return gb, as, yg, by, need, all
end

local function pname(x) return NAMES[x.pid] or ("id " .. x.pid) end
local function mine(x) return USER_CLUB ~= nil and MAIN[x.pid] == USER_CLUB end
local function date_text()
    return string.format("%02d/%02d/%d", DATA.latest % 100, math.floor(DATA.latest / 100) % 100,
        math.floor(DATA.latest / 10000))
end

local function clean(s) return (tostring(s):gsub("[\t\n]", " ")) end

-- Team of the Matchday: best eleven of one matchday of your league, always 4-3-3, and the second best of every place.
-- Points: performance compared with everyone in the same match, goals, assists, a win, a clean sheet (keeper, defence, DMF)
local TM = { goal = 1, assist = 0.75, win = 0.5, cs_gk = 1.5, cs = 1 }
-- place: label, x and y on the pitch (0-100, attack at the top), registered positions, positions used when nobody is left
local PLACES = {
    { "GK", 50, 88, { 0 }, {} },
    { "LB", 13, 63, { 2 }, { 3, 6, 1 } }, { "CB", 37, 66, { 1 }, { 2, 3, 4 } }, { "CB", 63, 66, { 1 }, { 2, 3, 4 } }, { "RB", 87, 63, { 3 }, { 2, 7, 1 } },
    { "DMF", 50, 43, { 4 }, { 5, 8 } }, { "CMF", 24, 37, { 5, 8 }, { 4, 6, 7 } }, { "CMF", 76, 37, { 5, 8 }, { 4, 6, 7 } },
    { "LWF", 17, 13, { 9, 6 }, { 10, 7, 11, 8, 12 } }, { "CF", 50, 11, { 12, 11 }, { 9, 10, 8 } }, { "RWF", 83, 13, { 10, 7 }, { 9, 6, 11, 8, 12 } },
}

local function league_name(tid)
    for _, t in ipairs(TROPHIES) do
        if t.kind == "league" then for _, c in ipairs(t.comps) do if c == tid then return t.name end end end
    end
    return "your league"
end
-- "1st in LaLiga": your place in the table of the matches played so far, or nil
local function league_place()
    if not USER_CLUB then return nil end
    local parts, ms, tid, n = league_parts(DATA.list, DATA.season), {}, nil, 0
    for _, mt in ipairs(DATA.list) do
        if parts[mt.tid] and mt.season == DATA.season and not mt.friendly and #mt.rows > 0 then
            ms[#ms + 1] = mt
            if mt.home == USER_CLUB or mt.away == USER_CLUB then tid, n = mt.tid, n + 1 end
        end
    end
    if n == 0 then return nil end
    local _, _, list = table_winner(ms, HEAD_TO_HEAD[tid])
    for i, x in ipairs(list) do if x.ci == USER_CLUB then return i, league_name(tid) end end
end

-- completed matchdays of your league this season, oldest first: { tid, round, list = matches, first, last }
local function matchdays()
    if not USER_CLUB then return {} end
    if DATA.matchdays then return DATA.matchdays end
    local parts, by, out = league_parts(DATA.list, DATA.season), {}, {}
    for _, mt in ipairs(DATA.list) do
        if parts[mt.tid] and mt.season == DATA.season and not mt.friendly then
            local id = mt.tid * 256 + mt.round
            local d = by[id]
            if not d then d = { tid = mt.tid, round = mt.round, list = {}, keys = {}, open = 0 }; by[id] = d end
            d.list[#d.list + 1] = mt
            d.keys[#d.keys + 1] = mt.key
            if #mt.rows == 0 then d.open = d.open + 1 end
        end
    end
    for _, d in pairs(by) do
        if d.open == 0 and #d.list >= 3 then
            table.sort(d.keys)
            d.first, d.last, d.mid = d.keys[1], d.keys[#d.keys], d.keys[math.ceil(#d.keys / 2)]     -- mid: a postponed match does not move the matchday
            out[#out + 1] = d
        end
    end
    table.sort(out, function(x, z)
        if x.mid ~= z.mid then return x.mid < z.mid end
        if x.tid ~= z.tid then return x.tid < z.tid end
        return x.round < z.round
    end)
    DATA.matchdays = out
    return out
end

-- first and second choice for every place: { place, xi = player, sub = player }
local function matchday_team(d)
    local bypos = {}
    for _, mt in ipairs(d.list) do
        for _, r in ipairs(mt.rows) do
            local home, pos = r[2] == mt.home, POS[r[1]] or -1
            local gf, ga = home and mt.hg or mt.ag, home and mt.ag or mt.hg
            local x = { pid = r[1], club = r[2], g = r[3], a = r[4], rat = r[5] }
            x.s = r[6] + r[3] * TM.goal + r[4] * TM.assist + (gf > ga and TM.win or 0)
            if ga == 0 then x.s = x.s + (pos == 0 and TM.cs_gk or pos >= 1 and pos <= 4 and TM.cs or 0) end
            if r[5] > 0 then
                bypos[pos] = bypos[pos] or {}
                table.insert(bypos[pos], x)
            end
        end
    end
    local used, out = {}, {}
    local function best(list)
        local b
        for _, p in ipairs(list) do
            for _, x in ipairs(bypos[p] or {}) do
                if not used[x.pid] and (not b or x.s > b.s or (x.s == b.s and x.pid < b.pid)) then b = x end
            end
        end
        if b then used[b.pid] = true end
        return b
    end
    for i, pl in ipairs(PLACES) do out[i] = { place = pl } end
    for _, k in ipairs({ "xi", "sub" }) do                      -- real positions first, then fill the gaps
        for n = 4, 5 do
            for i, pl in ipairs(PLACES) do if not out[i][k] then out[i][k] = best(pl[n]) end end
        end
    end
    return out
end

-- World Player of the Season ---------------------------------------------------------------
local DIRTY = false                     -- the window knows less than we do
local AW = nil                          -- { phase, season, league, nominees, cer }
local AWARD_TAB = 7                        -- index of the World Player of the Season tab in the window (0-based)

local function ordinal(n)
    local s = "th"
    if n % 100 < 11 or n % 100 > 13 then
        if n % 10 == 1 then s = "st" elseif n % 10 == 2 then s = "nd" elseif n % 10 == 3 then s = "rd" end
    end
    return n .. s
end

local function days_until(key) return daynum(key) - daynum(DATA.latest) end
local MONTHS = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" }
local function long_date(k) return string.format("%d %s %d", k % 100, MONTHS[math.floor(k / 100) % 100], math.floor(k / 10000)) end
-- season id used in the files: "2026-27", or "2027" for January-December leagues
local function season_id(S) return CAL and tostring(S) or string.format("%d-%02d", S, (S + 1) % 100) end
local function season_label(id) return (tostring(id):gsub("-", "/")) end

-- your league this season: matches played / left, the nominee date, and all matches your club still has to play
local function league_info()
    if not USER_CLUB then return nil end
    local parts = league_parts(DATA.list, DATA.season)
    local keys, played, left_all = {}, 0, 0
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and not mt.friendly and (mt.home == USER_CLUB or mt.away == USER_CLUB) then
            if #mt.rows == 0 then left_all = left_all + 1 end
            if parts[mt.tid] then
                keys[#keys + 1] = mt.key
                if #mt.rows > 0 then played = played + 1 end
            end
        end
    end
    if #keys == 0 then return nil end
    table.sort(keys)
    local need = math.ceil(#keys * NOM_SHARE - 1e-6)
    while CAL and need < #keys and keys[need] < DATA.season * 10000 + 1001 do need = need + 1 end     -- calendar year: not before October
    return { total = #keys, played = played, left = #keys - played, left_all = left_all, need = need, nomkey = keys[need] }
end

-- the race: everyone with enough appearances, best score first. locked = the rows of the announced nominees:
-- from nominee day on only these players can win
local function race(locked)
    local r, only = {}, nil
    if locked and #locked > 0 then
        only = {}
        for _, x in ipairs(locked) do only[x.pid] = true end
    end
    for _, x in ipairs(aggregate()) do
        if only then
            if only[x.pid] then r[#r + 1] = x end
        elseif x.app >= MIN_APPS then
            r[#r + 1] = x
        end
    end
    table.sort(r, function(x, z) return x.score > z.score end)
    local out, gks = {}, 0
    for _, x in ipairs(r) do
        if #out >= NOMINEES then break end
        if x.gk then gks = gks + 1 end
        if only or not x.gk or gks <= MAX_GK then
        local i = #out + 1
        out[i] = { rank = i, pid = x.pid, name = pname(x), club = club_name(MAIN[x.pid]), age = age_in(x.pid, math.floor(DATA.latest / 10000)) or 0,
                   g = x.g, a = x.a, avg = x.avg, app = x.app, score = x.score, tr = x.tr, trn = x.trn or "" }
        end
    end
    return out
end

-- timelines ------------------------------------------------------------------
-- A record = one season of one timeline. It holds check points: a date plus, for six big competitions, the sum of
-- match_sig over all matches played before that date. A record belongs to the loaded save when its newest check point
-- matches. If only older check points match, the save split off (or is an older save): it gets its own copy, holding
-- only what had already happened at the last common check point.
local RECS, NREC = nil, 0               -- all records, read once, and the highest number (deleted files leave gaps)
local CUR = nil                         -- the record of the loaded save
-- the page My Club: kind, title, unit
local CLUB = { KINDS = { { "pl", "Player of the Season", "points" }, { "gb", "Top scorer", "goals" }, { "as", "Top assists", "assists" },
    { "rt", "Best rating", "average" }, { "yg", "Best young player", "points" }, { "gk", "Best goalkeeper", "points" }, { "df", "Best defender", "points" },
    { "mf", "Best midfielder", "points" }, { "dm", "Best defensive midfielder", "points" } }, RATED = 20 }     -- RATED: matches a rating needs to be a record
local MAX_CP = 150

local function rec_path(n) return DATA_DIR .. string.format("timeline_%03d.txt", n) end
local function fields(line)
    local p = {}
    for v in (line .. "\t"):gmatch("([^\t]*)\t") do p[#p + 1] = v end
    return p
end

local function read_rec(n)
    local f = io.open(rec_path(n), "r")
    if not f then return nil end
    local r = { n = n, start = 0, season = "", prev = 0, final = 0, reveal = 0, final_on = 0, reveal_on = 0,
                seen_nom = 0, seen_cer = 0, told_nom = 0, told_cer = 0, nom_on = 0, tops = {}, my = {}, comps = {}, cps = {}, rows = {} }
    for line in f:lines() do
        local p = fields((line:gsub("\r", "")))
        local k = p[1]
        if k == "SEASON" then r.season, r.start = p[2] or "", tonumber(p[3]) or 0
        elseif k == "PREV" then r.prev = tonumber(p[2]) or 0
        elseif k == "STATE" then
            r.final, r.final_on, r.reveal, r.reveal_on = tonumber(p[2]) or 0, tonumber(p[3]) or 0, tonumber(p[4]) or 0, tonumber(p[5]) or 0
        elseif k == "SEEN" then r.seen_nom, r.seen_cer = tonumber(p[2]) or 0, tonumber(p[3]) or 0
        elseif k == "NOM" then r.nom_on = tonumber(p[2]) or 0
        elseif k == "TOLD" then r.told_nom, r.told_cer = tonumber(p[2]) or 0, tonumber(p[3]) or 0
        elseif k == "COMPS" then for i = 2, #p do r.comps[#r.comps + 1] = tonumber(p[i]) end
        elseif k == "CP" then
            local cp = { date = tonumber(p[2]) or 0 }
            for i = 3, #p do cp[i - 2] = tonumber(p[i]) or 0 end
            r.cps[#r.cps + 1] = cp
        elseif k == "TOP" then
            r.tops[#r.tops + 1] = { kind = p[2], rank = tonumber(p[3]) or 0, pid = tonumber(p[4]), name = p[5] or "", club = p[6] or "", value = p[7] or "" }
        elseif k == "WORLD" then r.arc, r.arc_on = tonumber(p[2]), tonumber(p[3]) or 0
        elseif k == "CLUB" then r.club = p[2] ~= "" and p[2] or nil
        elseif k == "MY" then
            r.my[p[2] or ""] = { pid = tonumber(p[3]) or 0, name = p[4] or "", v = tonumber(p[5]) or 0, app = tonumber(p[6]) or 0,
                g = tonumber(p[7]) or 0, a = tonumber(p[8]) or 0, avg = tonumber(p[9]) or 0, age = tonumber(p[10]) or 0 }
        elseif tonumber(k) then
            r.rows[#r.rows + 1] = { rank = tonumber(k), pid = tonumber(p[2]), name = p[3], club = p[4],
                g = tonumber(p[5]) or 0, a = tonumber(p[6]) or 0, avg = tonumber(p[7]) or 0,
                app = tonumber(p[8]) or 0, score = tonumber(p[9]) or 0, age = tonumber(p[10]) or 0,
                tr = tonumber(p[11]) or 0, trn = p[12] or "" }
        end
    end
    f:close()
    return r
end

local function write_rec(r)
    local L = {}
    local function add(...) L[#L + 1] = string.format(...) end
    add("SEASON\t%s\t%d", r.season, r.start)
    add("PREV\t%d", r.prev)
    add("STATE\t%d\t%d\t%d\t%d", r.final, r.final_on, r.reveal, r.reveal_on)
    add("SEEN\t%d\t%d", r.seen_nom, r.seen_cer)
    add("TOLD\t%d\t%d", r.told_nom, r.told_cer)
    add("NOM\t%d", r.nom_on)
    L[#L + 1] = "COMPS\t" .. table.concat(r.comps, "\t")
    for _, cp in ipairs(r.cps) do
        local t = { "CP", cp.date }
        for i = 1, #r.comps do t[#t + 1] = string.format("%.0f", cp[i] or 0) end
        L[#L + 1] = table.concat(t, "\t")
    end
    for _, x in ipairs(r.rows) do
        add("%d\t%d\t%s\t%s\t%d\t%d\t%.2f\t%d\t%.1f\t%d\t%.1f\t%s", x.rank, x.pid, clean(x.name), clean(x.club),
            x.g, x.a, x.avg, x.app, x.score, x.age or 0, x.tr or 0, clean(x.trn or ""))
    end
    for _, x in ipairs(r.tops) do
        L[#L + 1] = table.concat({ "TOP", x.kind, x.rank, x.pid or 0, clean(x.name), clean(x.club), clean(x.value) }, "\t")
    end
    if r.arc then add("WORLD\t%d\t%d", r.arc, r.arc_on) end       -- the file with the matches the game has deleted
    if r.club then                                              -- the best of your club
        L[#L + 1] = "CLUB\t" .. clean(r.club)
        for _, q in ipairs(CLUB.KINDS) do
            local x = r.my[q[1]]
            if x then add("MY\t%s\t%d\t%s\t%.4f\t%d\t%d\t%d\t%.2f\t%d", q[1], x.pid, clean(x.name), x.v, x.app, x.g, x.a, x.avg, x.age) end
        end
    end
    local text = table.concat(L, "\n") .. "\n"
    if r.text == text then return end
    local f = io.open(rec_path(r.n), "w")
    if not f then log("could not write timeline " .. r.n); return end
    f:write(text); f:close()
    r.text = text
end

local function load_recs()
    if RECS then return end
    RECS = {}
    local n, missing = 0, 0
    while missing < 25 do
        n = n + 1
        local r = read_rec(n)
        if r then RECS[n], NREC, missing = r, n, 0 else missing = missing + 1 end
    end
    -- before version 1.2.3 a calendar year got a second, empty record when the game deleted its matches at new year
    local function sum(cp) local v = 0; for i = 1, 6 do v = v + (cp[i] or 0) end return v end
    for n = 1, NREC do
        local p = RECS[n]
        local c = p and p.cps
        if p and p.final == 0 and #p.rows == 0 and #c >= 2 and sum(c[#c]) == 0 and sum(c[1]) > 0 then
            local best = nil
            for k = 1, NREC do
                local q = RECS[k]
                if q and k ~= n and q.season == p.season and #q.cps > #c and q.cps[1].date == c[1].date and sum(q.cps[1]) == sum(c[1])
                   and table.concat(q.comps, " ") == table.concat(p.comps, " ") and (not best or q.final > best.final or (q.final == best.final and #q.cps > #best.cps)) then best = q end
            end
            if best then
                for k = 1, NREC do
                    local q = RECS[k]
                    if q and q.prev == n then q.prev = best.n; write_rec(q); log("timeline " .. k .. ": last season = " .. best.n .. " (repaired)") end
                end
                RECS[n] = nil
            end
        end
    end
end

-- sums over the loaded save: sum(comp, from, before) = nil when the save has no matches of that competition then
local function make_sums()
    local by = {}
    for _, mt in ipairs(DATA.list) do
        if not mt.arc then
            local t = by[mt.tid]
            if not t then t = {}; by[mt.tid] = t end
            t[#t + 1] = mt
        end
    end
    local cache = {}
    return function(tid, from, before)
        local t = by[tid]
        if not t then return nil end
        local id = tid .. " " .. from .. " " .. before
        local c = cache[id]
        if c == nil then
            local sum, any = 0, false
            for _, mt in ipairs(t) do
                if mt.key >= from and mt.key < before then
                    any = true
                    if mt.sig then sum = sum + mt.sig end
                end
            end
            c = any and sum or false
            cache[id] = c
        end
        return c or nil
    end
end

local function season_from(r) return r.season:find("-", 1, true) and r.start * 10000 + 701 or r.start * 10000 + 101 end

-- does this check point fit the loaded save? true / false, or nil when there is nothing to compare.
-- Second result: real results were compared (not only "nothing played yet")
local function cp_fits(r, cp, sums)
    if cp.date > DATA.latest then return false end
    local from, compared, real = season_from(r), false, false
    for i, tid in ipairs(r.comps) do
        local v = sums(tid, from, cp.date)
        if v then
            compared = true
            if v ~= 0 then real = true end
            if v ~= cp[i] then return false, real end
        elseif cp[i] == 0 then
            compared = true
        end
    end
    if not compared then return nil end
    return true, real
end

-- number of the last check point that fits (0 = none), and whether the old matches could be compared at all
local function common_point(r, sums)
    local last, known = 0, false
    for i, cp in ipairs(r.cps) do
        local f, real = cp_fits(r, cp, sums)
        if real then known = true end
        if f then last = i elseif f == false then break end
    end
    return last, known
end

local function big_comps()
    local cnt, ids = {}, {}
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and not mt.friendly then
            if not cnt[mt.tid] then cnt[mt.tid] = 0; ids[#ids + 1] = mt.tid end
            cnt[mt.tid] = cnt[mt.tid] + 1
        end
    end
    table.sort(ids, function(x, z) if cnt[x] ~= cnt[z] then return cnt[x] > cnt[z] end return x < z end)
    local out = {}
    for i = 1, math.min(6, #ids) do out[i] = ids[i] end
    return out
end

local function add_cp(r, sums)
    local from, cp = season_from(r), { date = DATA.latest }
    for i, tid in ipairs(r.comps) do cp[i] = sums(tid, from, DATA.latest) or 0 end
    local last = r.cps[#r.cps]
    if last and last.date >= cp.date then return end
    r.cps[#r.cps + 1] = cp
    if #r.cps > MAX_CP then                                   -- thin out the older ones
        local keep = {}
        for i, c in ipairs(r.cps) do if i % 2 == 1 or i > #r.cps - 30 then keep[#keep + 1] = c end end
        r.cps = keep
    end
end

-- has this record seen real results?
local function has_results(r)
    for _, cp in ipairs(r.cps) do for i = 1, #r.comps do if (cp[i] or 0) ~= 0 then return true end end end
    return false
end
-- last season's record for a save that has no record in this season yet
local function find_prev(sums)
    local best, bd, guess = nil, -1, nil
    for n = 1, NREC do
        local r = RECS[n]
        if r and has_results(r) and (r.start == DATA.season - 1 or (r.start == DATA.season and r.season ~= season_id(DATA.season))) then
            local c, known = common_point(r, sums)
            if known then
                if c == #r.cps and c > 0 and r.cps[c].date >= bd then best, bd = r, r.cps[c].date end
            else
                guess = r                                     -- old matches are gone from the save: newest record
            end
        end
    end
    -- a few weeks in Europe before the move to a club that goes by calendar year: no season of its own
    if best and CAL and best.start == DATA.season and #best.rows == 0 then return best.prev end
    if best then return best.n end
    if CUR and CUR.start < DATA.season then return CUR.n end  -- the save that was open when the season changed
    return guess and guess.n or 0
end

-- on 1 July the game deletes the matches of all leagues that have just finished. Until the new season starts only the leagues
-- that go by calendar year are left: that is no new season, its record is the one that saw the end of the season
local function cleared_record(sums, id)
    local mo = math.floor(DATA.latest / 100) % 100
    if CAL then if mo < 11 then return nil end                  -- your league goes by calendar year: the same at new year
    elseif mo < 4 or mo > 6 then return nil end
    local function fits(r)
        local last = r and r.season == id and r.cps[#r.cps]
        if not last or last.date < (CAL and r.start * 10000 + 1101 or (r.start + 1) * 10000 + 401) or not has_results(r) then return false end
        for _, tid in ipairs(r.comps) do
            local v = sums(tid, season_from(r), 99999999)
            if v and v ~= 0 then return false end
        end
        return true
    end
    if fits(CUR) then return CUR end
    local best = nil
    for n = 1, NREC do
        local r = RECS[n]
        if fits(r) and (not best or r.final >= best.final) then best = r end
    end
    return best
end

-- find (or make) the record of the loaded save
local function find_record()
    load_recs()
    local sums, id = make_sums(), season_id(DATA.season)
    local old = cleared_record(sums, id)
    DATA.cleared = old ~= nil
    if old then CUR = old; return old end
    local best, bc, bdate = nil, 0, -1
    for n = 1, NREC do
        local r = RECS[n]
        if r and r.season == id then
            local c = common_point(r, sums)
            if c > 0 then
                local d = r.cps[c].date
                local whole, bwhole = c == #r.cps, best and bc == #best.cps
                if not best or d > bdate or (d == bdate and ((whole and not bwhole) or
                    (whole == bwhole and r.reveal > best.reveal))) then best, bc, bdate = r, c, d end
            end
        end
    end
    local rec
    if best and bc == #best.cps then
        rec = best
    else
        rec = { n = NREC + 1, start = DATA.season, season = id, prev = 0, final = 0, reveal = 0, final_on = 0, reveal_on = 0,
                seen_nom = 0, seen_cer = 0, told_nom = 0, told_cer = 0, nom_on = 0, tops = {}, my = {}, comps = big_comps(), cps = {}, rows = {} }
        if best then
            rec.prev, rec.comps = best.prev, best.comps
            for i = 1, bc do rec.cps[i] = best.cps[i] end
            if best.seen_nom <= bdate then rec.seen_nom = best.seen_nom end
            if best.seen_cer <= bdate then rec.seen_cer = best.seen_cer end
            if best.told_nom <= bdate then rec.told_nom = best.told_nom end
            if best.told_cer <= bdate then rec.told_cer = best.told_cer end
            if best.arc and best.arc_on <= bdate then rec.arc, rec.arc_on = best.arc, best.arc_on end
            if best.nom_on > 0 and best.nom_on <= bdate then rec.nom_on, rec.rows = best.nom_on, best.rows end
            if best.final == 1 and best.final_on <= bdate then
                rec.final, rec.final_on, rec.rows, rec.tops = 1, best.final_on, best.rows, best.tops
                if best.reveal_on <= bdate then rec.reveal, rec.reveal_on = best.reveal, best.reveal_on end
            end
        else
            rec.prev = find_prev(sums)
        end
        RECS[rec.n], NREC = rec, rec.n
        log(string.format("timeline %d: season %s, %s, last season = %s", rec.n, id,
            best and ("split from timeline " .. best.n .. " at " .. bdate) or "new", rec.prev > 0 and rec.prev or "none"))
    end
    add_cp(rec, sums)
    CUR = rec
    return rec
end

local function prev_rec(r) return r and RECS and RECS[r.prev] or nil end

-- the whole world --------------------------------------------------------------------
-- (Your own club goes by calendar year: the same the other way round. On 1 July the game deletes the spring of Europe.)
-- At new year the game deletes the matches of all leagues that go by calendar year (Americas, Asia): in June half of their
-- season is missing. So the match table is compared with the one seen before. When whole competitions have disappeared and
-- everything else is still there, the save is the same career a little later: the lost matches go to a file
-- (world_<number>.txt, the season's record knows the number) and are added to the match table every time it is read.
local ARC = { files = {}, prev = nil }

function ARC.id(mt) return mt.sig * 1000 + mt.tid end           -- a played match

function ARC.write(list)
    local n = 1
    while true do
        local f = io.open(string.format("%sworld_%03d.txt", DATA_DIR, n), "r")
        if not f then break end
        f:close(); n = n + 1
    end
    local f = io.open(string.format("%sworld_%03d.txt", DATA_DIR, n), "w")
    if not f then return nil end
    for _, mt in ipairs(list) do
        f:write(string.format("M\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", mt.key, mt.tid, mt.sig or 0, mt.home, mt.away, TEAMID[mt.home] or 0,
            TEAMID[mt.away] or 0, mt.round, mt.hg, mt.hp, mt.ag, mt.ap))
        local L = {}
        for i, x in ipairs(mt.rows) do
            L[i] = string.format("%d,%d,%d,%d,%.1f,%.3f", x[1], x[2] == mt.home and x[8] or x[8] + 17, x[3], x[4], x[5], x[6])
        end
        f:write(table.concat(L, " "), "\n")
    end
    f:write("END\n")
    f:close()
    ARC.files[n] = list
    return n
end

function ARC.read(n)
    if ARC.files[n] ~= nil then return ARC.files[n] or nil end
    ARC.files[n] = false
    local f = io.open(string.format("%sworld_%03d.txt", DATA_DIR, n), "r")
    if not f then log("world: file " .. n .. " is missing"); return nil end
    local list, mt, whole = {}, nil, false
    for line in f:lines() do
        if line:sub(1, 3) == "END" then whole = true
        elseif line:sub(1, 1) == "M" then
            local v, i = {}, 0
            for q in line:gmatch("%d+") do i = i + 1; v[i] = tonumber(q) end
            mt = nil
            if i == 12 then
                mt = { arc = true, key = v[1], tid = v[2], sig = v[3] > 0 and v[3] or nil, home = v[4], away = v[5], th = v[6], ta = v[7], round = v[8],
                    hg = v[9], hp = v[10], ag = v[11], ap = v[12], rows = {} }
                list[#list + 1] = mt
            end
        elseif mt then
            for pid, slot, g, a, rt, pf in line:gmatch("(%d+),(%d+),(%d+),(%d+),([%d%.]+),([%-%d%.]+)") do
                slot = tonumber(slot)
                mt.rows[#mt.rows + 1] = { tonumber(pid), slot < 17 and mt.home or mt.away, tonumber(g), tonumber(a), tonumber(rt), tonumber(pf), slot % 17 == 0, slot % 17 }
            end
            mt = nil
        end
    end
    f:close()
    if not whole then log("world: file " .. n .. " is not complete") end
    ARC.files[n] = list
    return list
end

-- competitions that have disappeared since the last look, or nil when this is not the same career a little later
function ARC.gone(have)
    local p, mo = ARC.prev, math.floor(DATA.latest / 100) % 100
    if not p then return nil end
    -- the deleted leagues can have had the latest match: then the save looks a few days older than before
    local days = daynum(DATA.latest) - daynum(p.latest)
    if days > 150 or days < -40 then return nil end
    if CAL then if mo < 6 or mo > 10 then return nil end elseif mo > 3 and mo < 11 then return nil end
    local gone, same, lost, any = {}, 0, 0, 0
    for tid, t in pairs(p.tids) do
        local n, k = 0, 0
        for _, mt in ipairs(t) do
            if mt.sig and season_of(mt.key) == DATA.season then
                n = n + 1
                if have[ARC.id(mt)] then k = k + 1 end
            end
        end
        if n > 0 and k == 0 then gone[tid] = t; any = any + n
        else same, lost = same + k, lost + n - k end
    end
    if any == 0 then return nil end
    if days < 0 and (lost > 0 or any < 300) then return nil end -- really an older save
    if same < 50 or lost > same * 0.02 then
        log(string.format("world: another career (%d matches the same, %d not)", same, lost))
        return nil
    end
    return gone
end

function ARC.step(r)
    if DATA.arced then return end
    DATA.arced = true
    local have = {}
    for _, mt in ipairs(DATA.list) do if mt.sig then have[ARC.id(mt)] = true end end
    local gone = not DATA.cleared and ARC.gone(have)
    if gone then
        local list, seen, n = {}, {}, 0
        local first = CAL and (DATA.season - 1) * 10000 + 701 or DATA.season * 10000 + 101
        for _, mt in ipairs(r.arc and ARC.read(r.arc) or {}) do
            if mt.sig then seen[ARC.id(mt)] = true; list[#list + 1] = mt end
        end
        local before = #list
        local cal = {}                                          -- titles need all matches of their own season
        for _, T1 in ipairs(TROPHIES) do if CAL or T1.cal then for _, tid in ipairs(T1.comps) do cal[tid] = true end end end
        for tid, t in pairs(gone) do
            for _, mt in ipairs(t) do
                if not mt.friendly and (season_of(mt.key) == DATA.season or cal[tid] and mt.key >= first) then
                    if mt.sig then
                        if not seen[ARC.id(mt)] then
                            local c = {}
                            for k, v in pairs(mt) do c[k] = v end
                            c.arc, c.th, c.ta = true, TEAMID[mt.home] or 0, TEAMID[mt.away] or 0
                            list[#list + 1] = c
                            if season_of(mt.key) == DATA.season then n = n + 1 end
                        end
                    elseif mt.home ~= USER_CLUB and mt.away ~= USER_CLUB then       -- not played when we looked last: no title without it
                        list[#list + 1] = { arc = true, key = mt.key, tid = mt.tid, home = mt.home, away = mt.away, th = TEAMID[mt.home] or 0,
                            ta = TEAMID[mt.away] or 0, round = mt.round, hg = 0, hp = 0, ag = 0, ap = 0, rows = {} }
                    end
                end
            end
        end
        if n > 0 then
            table.sort(list, function(x, z) return x.key < z.key end)
            local f = ARC.write(list)
            if f then
                r.arc, r.arc_on = f, DATA.latest
                if r.final == 0 and r.nom_on > 0 then r.rows, r.nom_on, r.told_nom, r.seen_nom = {}, 0, 0, 0 end      -- named without half of the world
                log(string.format("world: %d matches of this season saved from the deleted leagues (file %d, %d matches, last look %d)", n, f, #list, ARC.prev.latest))
            end
        end
    end
    -- what the next look compares with: only what the game has itself
    local p = { season = DATA.season, latest = DATA.latest, tids = {} }
    for _, mt in ipairs(DATA.list) do
        if not mt.friendly and mt.key >= (DATA.season - 1) * 10000 + 701 then
            local t = p.tids[mt.tid]
            if not t then t = {}; p.tids[mt.tid] = t end
            t[#t + 1] = mt
        end
    end
    if not DATA.cleared then ARC.prev = p end
    local list = not DATA.cleared and r.arc and ARC.read(r.arc)
    if list then
        local n = 0
        for _, mt in ipairs(list) do
            if not mt.sig or not have[ARC.id(mt)] then
                mt.season = season_of(mt.key)
                TEAMID[mt.home], TEAMID[mt.away] = TEAMID[mt.home] or mt.th, TEAMID[mt.away] or mt.ta
                DATA.list[#DATA.list + 1] = mt
                n = n + 1
            end
        end
        DATA.trophies, DATA.fair = nil, nil
        MAIN = main_clubs()
        log(string.format("world: %d saved matches added", n))
    end
end

-- top 3 of the open awards, kept with the season's record: gb = Golden Boot, as = Top Assists, yg = Best Young Player,
-- gk = Best Goalkeeper, df = Best Defender, mf = Best Midfielder, dm = Best Defensive Midfielder
local function top_three()
    local gb, as, yg, by, _, all = rankings()
    CLUB.rk = { gb = gb, as = as, yg = yg, by = by, all = all }
    local out = {}
    local function take(kind, list, value)
        for i = 1, math.min(3, #list) do
            local x = list[i]
            out[#out + 1] = { kind = kind, rank = i, pid = x.pid, name = pname(x), club = club_name(MAIN[x.pid]), value = value(x) }
        end
    end
    take("gb", gb, function(x) return x.g end)
    take("as", as, function(x) return x.a end)
    take("yg", yg, function(x) return string.format("%.1f", x.score) end)
    for _, k in ipairs({ "gk", "df", "mf", "dm" }) do take(k, by[k], function(x) return string.format("%.1f", x.rscore) end) end
    return out
end

-- the finished seasons of the loaded save, newest first: their records. This season counts after its ceremony
local function history()
    local out, r, guard = {}, CUR, 0
    while r and guard < 100 do
        if (r ~= CUR or r.reveal >= 11) and (#r.rows > 0 or #r.tops > 0) then out[#out + 1] = r end
        r, guard = prev_rec(r), guard + 1
    end
    return out
end

-- My Club ---------------------------------------------------------------------------
-- the best player of your club in every category, kept with the season's record
function CLUB.update(r)
    local k = CLUB.rk
    CLUB.rk = nil
    if DATA.cleared or not USER_CLUB then return end
    if not k then
        local gb, as, yg, by, _, all = rankings()
        k = { gb = gb, as = as, yg = yg, by = by, all = all }
    end
    local my, most = {}, 0
    local function put(kind, x, v)
        if v <= 0 then return end                               -- minus points are nobody's best
        my[kind] = { pid = x.pid, name = pname(x), v = v, app = x.app, g = x.g, a = x.a, avg = x.avg, age = season_age(x.pid) or 0 }
    end
    for _, x in ipairs(k.all) do if mine(x) and x.app > most then most = x.app end end
    if most == 0 then return end                                -- no match yet
    local need = math.max(1, math.min(CLUB.RATED, math.ceil(most / 2)))
    for _, x in ipairs(k.all) do
        if mine(x) then
            if not my.pl or x.score > my.pl.v or (x.score == my.pl.v and x.pid < my.pl.pid) then put("pl", x, x.score) end
            if x.app >= need and x.avg > 0 and (not my.rt or x.avg > my.rt.v or (x.avg == my.rt.v and x.pid < my.rt.pid)) then put("rt", x, x.avg) end
        end
    end
    local function first(kind, list, val) for _, x in ipairs(list) do if mine(x) then put(kind, x, x[val]); return end end end
    first("gb", k.gb, "g"); first("as", k.as, "a"); first("yg", k.yg, "score")
    for _, q in ipairs({ "gk", "df", "mf", "dm" }) do first(q, k.by[q], "rscore") end
    r.club, r.my = club_name(USER_CLUB), my
end

-- seasons from before version 1.1: what the nominees and the top 3 say about the club
function CLUB.old(r, club)
    local my, by = {}, {}
    local function put(kind, x, v)
        if v and v > 0 and (not my[kind] or v > my[kind].v) then
            my[kind] = { pid = x.pid or 0, name = x.name, v = v, app = x.app or 0, g = x.g or 0, a = x.a or 0, avg = x.avg or 0, age = x.age or 0 }
        end
    end
    for _, x in ipairs(r.rows) do
        by[x.pid or 0] = x
        if x.club == club then
            put("pl", x, x.score); put("gb", x, x.g); put("as", x, x.a)
            if x.app >= CLUB.RATED then put("rt", x, x.avg) end
        end
    end
    for _, x in ipairs(r.tops) do
        if x.club == club then
            local y = by[x.pid or 0] or {}
            put(x.kind, { pid = x.pid, name = x.name, app = y.app, g = y.g or (x.kind == "gb" and tonumber(x.value)) or nil,
                a = y.a or (x.kind == "as" and tonumber(x.value)) or nil, avg = y.avg, age = y.age }, tonumber(x.value))
        end
    end
    return my
end

function CLUB.value(kind, v)
    return (kind == "gb" or kind == "as") and string.format("%d", v) or string.format(kind == "rt" and "%.2f" or "%.1f", v)
end
-- as it is shown: 6.284 and 6.279 are both 6.28
function CLUB.num(kind, x) return tonumber(CLUB.value(kind, x.v)) end

-- Sider has no next()
function CLUB.some(t) for _ in pairs(t) do return true end return false end

-- all seasons of the club, newest first: { rec, my, now }
function CLUB.seasons(club)
    local out, r, guard = {}, CUR, 0
    while r and guard < 100 do
        if not r.club or r.club == club then
            local my = CLUB.some(r.my) and r.my or CLUB.old(r, club)
            if r == CUR or CLUB.some(my) then out[#out + 1] = { rec = r, my = my, now = r == CUR } end
        end
        r, guard = prev_rec(r), guard + 1
    end
    return out
end

-- the record that season i has to beat. The running season: the best before it. A season in the past: the best of all the others.
-- Level: the older one keeps the record. Second result: season i holds it
function CLUB.record(list, i, kind)
    local best, at
    for j = #list, 1, -1 do                                     -- oldest first
        local x = list[j].my[kind]
        if x and j ~= i and not (kind == "rt" and x.app < CLUB.RATED) then
            if not best or CLUB.num(kind, x) > CLUB.num(kind, best) then best, at = x, j end
        end
    end
    local x = list[i].my[kind]
    if not x or (kind == "rt" and x.app < CLUB.RATED) then return best, at, false end
    if not best then return nil, nil, true end
    local v, b = CLUB.num(kind, x), CLUB.num(kind, best)
    return best, at, v > b or (v == b and at < i)
end

function CLUB.push(add)
    local club = USER_CLUB and club_name(USER_CLUB) or CUR and CUR.club
    add("TAB", "My Club", "club")
    add("CLUB", club or "", USER_CLUB and TEAMID[USER_CLUB] or club and NAMETEAM[club] or 0)
    if not club or not CUR then
        add("CLSEASON", season_label(season_id(DATA.season)), 1, "Whose records?", "Go to the Master League menu, then the mod knows your club.")
        return
    end
    local list = CLUB.seasons(club)
    local over = DATA.cleared or AW and AW.phase == "ended"
    for i, s in ipairs(list) do
        local L, had, held = {}, 0, 0
        local next_some = CLUB.some(s.my)                       -- your club has played
        for _, q in ipairs(CLUB.KINDS) do
            local kind, unit = q[1], q[3]
            local x = s.my[kind]
            local best, at, holds = CLUB.record(list, i, kind)
            if best then had = had + 1 end
            if holds and (best or not s.now) then held = held + 1 end
            local small, line, bar = "", "", 0
            if x then
                local n = x.app > 0 and (x.app .. (x.app == 1 and " match" or " matches")) or ""
                if kind == "pl" then small = string.format("%.1f points   |   %d goals, %d assists", x.v, x.g, x.a)
                elseif kind == "yg" then small = (x.age > 0 and "Age " .. x.age or "") .. (x.age > 0 and n ~= "" and ", " or "") .. n
                else small = n end
            end
            if holds then
                if not s.now then best = nil end                -- the one before it is only news in the running season
                line = s.now and (best and "New club record!" or "The first club record") or "Still the club record"
            elseif best then
                local v, b = x and CLUB.num(kind, x) or 0, CLUB.num(kind, best)
                local d = CLUB.value(kind, b - v)
                bar = b > 0 and v / b or 0
                if not x then line = s.now and not over and "Waiting to be beaten" or "Not recorded this season"
                elseif kind == "rt" and x.app < CLUB.RATED then line, bar = string.format("Counts from %d matches, %d so far", CLUB.RATED, x.app), x.app / CLUB.RATED
                elseif v == b then line = s.now and not over and "Level! A little more and it is beaten" or "Level with the record"
                elseif s.now and not over then
                    if kind == "gb" or kind == "as" then line = string.format("%d more to beat it", b - v + 1)
                    else line = d .. (kind == "rt" and " away from the record" or " points away from the record") end
                else
                    line = d .. " " .. (kind == "rt" and "" or (tonumber(d) == 1 and (unit:gsub("s$", "")) or unit) .. " ") .. "short of the record"
                end
            elseif not x and s.now and next_some then line = kind == "yg" and "Nobody of " .. YOUNG_AGE .. " or younger above 0 points" or "Nobody above 0 yet"
            elseif x then line = string.format("Counts from %d matches, %d so far", CLUB.RATED, x.app) end
            L[#L + 1] = { "CLROW", kind, q[2], unit, x and photo(x.pid, x.name) or 0, x and x.name or "", x and CLUB.value(kind, x.v) or "", small,
                holds and 1 or best and 2 or 0, best and photo(best.pid, best.name) or 0, best and best.name or "", best and CLUB.value(kind, best.v) or "",
                best and season_label(list[at].rec.season) or "", line, string.format("%.3f", bar) }
        end
        local big, small
        local function num(n) return n == 1 and "1 record" or n .. " records" end
        if not s.now then
            if held == 0 then big, small = "Every record of this season is beaten", "Records are made to be broken."
            else big, small = num(held) .. (held == 1 and " still stands" or " still stand"), "Dare to beat " .. (held == 1 and "it?" or "them?") end
        elseif had == 0 then
            if over then big, small = "The first records are set", "Dare to beat them next season?"
            else big, small = "Your first season here", "Every number you set now is the one to beat next season." end
        elseif over then
            if not CLUB.some(s.my) then big, small = had == 1 and "1 record to beat" or had .. " records to beat", "Dare to beat them next season?"
            elseif held == 0 then big, small = "The records survived", "Dare to beat them next season?"
            else big, small = num(held) .. " beaten!", held == had and "All of them. Dare to do it again next season?" or "Dare to beat the rest next season?" end
        elseif held == 0 then big, small = "Dare to beat your records this season?", had == 1 and "1 club record is waiting." or had .. " club records are waiting."
        elseif held == had then big, small = "Every record beaten!", "Now make them hard to beat next season."
        else big, small = string.format("%d of %d records beaten!", held, had), "Dare to beat the rest this season?" end
        add("CLSEASON", season_label(s.rec.season), s.now and 1 or 0, big, small)
        for _, l in ipairs(L) do add(unpack(l)) end
    end
end

-- a big final of this season is still to be played: its winner could still change the result.
-- Once its date has passed nobody waits for it any more
local function big_final_open()
    for _, mt in ipairs(DATA.list) do
        if mt.season == DATA.season and mt.round == FINAL_ROUND and BIG_FINALS[mt.tid] and #mt.rows == 0 and mt.key >= DATA.latest then return mt.key end
    end
    for _, k in ipairs(DATA.open_finals) do if season_of(k) == DATA.season and k >= DATA.latest then return k end end
    return nil
end

local function update_award()
    if not DATA then AW = nil; return end
    local S = DATA.season
    local L = league_info()
    if L and L.total <= 10 then L = nil end                                 -- fixtures not known yet
    local nomkey = L and L.nomkey or (S + 1) * 10000 + 201                  -- no club known: 1 February
    local first = CAL and S * 10000 + 1001 or 0                             -- calendar year: Europe has just started again in August
    if nomkey < first then nomkey = first end
    if L then L.nomkey = nomkey end
    local cerkey = CAL and S * 10000 + 1101 or (S + 1) * 10000 + 501        -- never before 1 November / 1 May
    local phase = "race"
    if L then
        if L.played >= L.need and DATA.latest >= first then phase = "nominees" end
        if L.left_all == 0 and DATA.latest >= cerkey and not big_final_open() then phase = "ended" end
    elseif DATA.latest >= nomkey then
        phase = "nominees"
    end
    local res = find_record()
    ARC.step(res)
    if DATA.latest < first and res.nom_on > 0 and res.final == 0 then       -- announced too early by version 1.2.1
        res.rows, res.nom_on, res.told_nom, res.seen_nom = {}, 0, 0, 0
    end
    -- already announced: a move to another club does not undo it
    if phase == "race" and res.nom_on > 0 then phase = "nominees" end
    if DATA.cleared then
        phase = "ended"
        if res.final == 0 and #res.rows > 0 then res.final, res.final_on, res.reveal = 1, DATA.latest, 0 end      -- nobody opened the menu at the end: the last names count
    end
    local out = phase ~= "race"                                             -- the nominees are known
    local current = DATA.cleared and res.rows or race()
    local cer = nil
    local prev = prev_rec(res)
    if prev and prev.reveal_on > DATA.latest then      -- revealed later, on another save: this save has its own ceremony
        local c = {}
        for k, v in pairs(prev) do c[k] = v end
        c.n, c.reveal, c.reveal_on, c.seen_cer, c.told_cer, c.text = NREC + 1, 0, 0, 0, 0, nil
        RECS[c.n], NREC = c, c.n; res.prev = c.n
        write_rec(c); prev = c
    end
    -- last season's snapshot becomes final once the new season has started
    if prev and prev.final == 0 and #prev.rows > 0 then prev.final, prev.final_on = 1, DATA.latest; write_rec(prev) end
    if (phase == "nominees" or phase == "ended") and res.final == 0 and #current > 0 then
        if #res.rows > 0 then current = race(res.rows) else res.nom_on = DATA.latest end     -- the names stay, the scores move on
        res.rows = current
        if phase == "ended" then
            res.final, res.final_on, res.reveal = 1, DATA.latest, 0
            log("World Player of the Season " .. res.season .. ": results fixed (timeline " .. res.n .. ")")
        end
    end
    -- the open awards are fixed together with the main one (records made before v0.13 get them now)
    if DATA.cleared then                                        -- nothing left to count
    elseif res.final_on == DATA.latest or res.final == 0 then
        res.tops = top_three()
    elseif phase == "ended" then                                -- awards that did not exist yet when it was fixed
        local have, add = {}, {}
        for _, x in ipairs(res.tops) do have[x.kind] = true end
        if not (have.gb and have.as and have.yg and have.gk and have.df and have.mf and have.dm) then
            for _, x in ipairs(res.tops) do add[#add + 1] = x end
            for _, x in ipairs(top_three()) do if not have[x.kind] then add[#add + 1] = x end end
            res.tops = add
        end
    end
    CLUB.update(res)
    write_rec(res)
    if prev and prev.final == 1 and prev.reveal < 11 then cer = prev
    elseif phase == "ended" and res.final == 1 then cer = res end
    AW = { phase = phase, season = season_id(S), nomkey = (CUR and CUR.nom_on > 0) and CUR.nom_on or nomkey, out = out, cerkey = cerkey, big = big_final_open(), league = L, nominees = current, cer = cer }
end

local function award_new()
    if not AW or not CUR then return false end
    if AW.cer and AW.cer.seen_cer == 0 then return true end
    return AW.phase == "nominees" and CUR.seen_nom == 0
end

local function on_tab(i)
    if i ~= AWARD_TAB or not AW or not CUR then return end
    if AW.cer and AW.cer.seen_cer == 0 then AW.cer.seen_cer = DATA.latest; write_rec(AW.cer) end
    if AW.phase == "nominees" and CUR.seen_nom == 0 then CUR.seen_nom = DATA.latest; write_rec(CUR) end
end

local function reveal_next()
    local c = AW and AW.cer
    if not c or c.reveal >= 11 then return end
    c.reveal = c.reveal + 1
    c.reveal_on = DATA.latest
    write_rec(c)
    if c.reveal == 11 then log("World Player of the Season " .. c.season .. ": winner revealed (timeline " .. c.n .. ")") end
end

-- window model (for seasonawards_ui.dll) --------------------------------------------
local function push_model()
    if not UI then return end
    local L = {}
    local function add(...)
        local f = { ... }
        for i = 1, #f do f[i] = clean(f[i]) end
        L[#L + 1] = table.concat(f, "\t")
    end
    if not DATA then
        add("HEADER", "World Season Awards")
        add("STATUS", status)
    else
        local head = "Season " .. season_label(season_id(DATA.season))
        if USER_CLUB then
            head = club_name(USER_CLUB) .. "   |   " .. head
            if HEADPIC and TEAMID[USER_CLUB] then head = "@b" .. TEAMID[USER_CLUB] .. "|" .. head end
        end
        local place, league = league_place()
        if place then head = head .. "   |   " .. ordinal(place) .. " in " .. league end
        add("HEADER", head)
        add("STATUS", (DATA.cleared and "The season is over: final results" or "Latest match " .. date_text()) .. "   |   " .. status)
        local gb, as, yg, by, need = rankings()
        -- 0 to 6: the awards. AWARD full name, what the value is, names of the numbers; HOW = a line of "How is this scored?";
        -- ARO your player, player id, name, club, team id, value, numbers
        local KIND = { ["Golden Boot"] = "gb", ["Top Assists"] = "as", ["Young Player"] = "yg", Keeper = "gk", Defender = "df", Midfielder = "mf", ["Def. Mid"] = "dm" }
        local function award(tab, name, unit, list, value, cols, how)
            add("TAB", tab)
            local t = { "AWARD", name, unit }
            for c = 1, #cols, 2 do t[#t + 1] = cols[c] end
            add(unpack(t))
            for _, h in ipairs(how) do add("HOW", h) end
            add("HOW", CAL and string.format("Season: 1 January to 31 December %d.", DATA.season) or
                string.format("Season: 1 July %d to 30 June %d.", DATA.season, DATA.season + 1))
            if DATA.cleared and CUR then                        -- between two seasons: the final top 3
                for _, x in ipairs(CUR.tops) do
                    if x.kind == KIND[tab] then
                        t = { "ARO", 0, photo(x.pid, x.name), x.name, x.club, NAMETEAM[x.club] or 0, x.value }
                        for c = 2, #cols, 2 do t[#t + 1] = (cols[c] == "g" and x.kind == "gb" or cols[c] == "a" and x.kind == "as") and x.value or "-" end
                        add(unpack(t))
                    end
                end
                return
            end
            for i = 1, math.min(TOP_UI, #list) do
                local x = list[i]
                local ci = MAIN[x.pid]
                t = { "ARO", mine(x) and 1 or 0, photo(x.pid, pname(x)), pname(x), club_name(ci), TEAMID[ci] or 0, value(x) }
                for c = 2, #cols, 2 do
                    local k = cols[c]
                    t[#t + 1] = k == "avg" and string.format("%.2f", x.avg) or k == "age" and (season_age(x.pid) or "-") or x[k]
                end
                add(unpack(t))
            end
        end
        local TR = "Trophies: up to 30 points each, by the share of the matches played"
        local PF = "Performance x%s: how much a player stands out in each match"
        award("Golden Boot", "Golden Boot", "goals", gb, function(x) return x.g end, { "Goals", "g", "Assists", "a", "Matches", "app", "Avg rating", "avg" },
            { "Most goals in all competitions.", "Level on goals: fewer matches, then more assists.", "Pre-season and the farewell match do not count." })
        award("Top Assists", "Top Assists", "assists", as, function(x) return x.a end, { "Assists", "a", "Goals", "g", "Matches", "app", "Avg rating", "avg" },
            { "Most assists in all competitions.", "Level on assists: fewer matches, then more goals.", "Simulated matches record fewer assists than played ones." })
        award("Young Player", "Best Young Player", "points", yg, function(x) return string.format("%.1f", x.score) end,
            { "Age", "age", "Goals", "g", "Assists", "a", "Matches", "app" },
            { string.format("Players of %d or younger when the season started.", YOUNG_AGE), string.format("Goal %d, assist %d", W_GOAL, W_ASSIST), string.format(PF, W_PERF), TR })
        for _, q in ipairs({
            { "Keeper", "Best Goalkeeper", "gk", { "Clean sheets", "cs", "Conceded", "con", "Avg rating", "avg", "Matches", "app" }, "Goalkeepers" },
            { "Defender", "Best Defender", "df", { "Clean sheets", "cs", "Goals", "g", "Assists", "a", "Matches", "app" }, "CB, LB and RB" },
            { "Midfielder", "Best Midfielder", "mf", { "Goals", "g", "Assists", "a", "Wins", "win", "Matches", "app" }, "CMF, AMF, LMF and RMF" },
            { "Def. Mid", "Best Defensive Midfielder", "dm", { "Clean sheets", "cs", "Assists", "a", "Wins", "win", "Matches", "app" }, "DMF" },
        }) do
            local w, parts = ROLE[q[3]], {}
            for _, p in ipairs({ { "Clean sheet", w.cs }, { "goal", w.goal }, { "assist", w.assist }, { "win", w.win } }) do
                if p[2] > 0 then parts[#parts + 1] = p[1] .. " " .. p[2] end
            end
            local line = table.concat(parts, ", "):gsub("^%l", string.upper)
            award(q[1], q[2], "points", by[q[3]], function(x) return string.format("%.1f", x.rscore) end, q[4],
                { string.format("%s with %d or more matches.", q[5], need), line, "Each goal conceded less than average: " .. w.less, string.format(PF, w.perf), TR })
        end
        -- 7: World Player of the Season
        add("TAB", "World Player", "ceremony", award_new() and 1 or 0)
        do                                                      -- its card on the page Awards; no names before the ceremony is over
            local c = AW and AW.cer
            local w = c and c.reveal >= 11 and c.rows[1]
            add("WPCARD", w and photo(w.pid, w.name) or 0, w and w.name or "", w and w.club or (c and "The votes are in" or AW and AW.phase ~= "race" and "The nominees are out" or "The race is on"),
                c and not w and "Open the ceremony" or "Go to Ceremony")
        end
        local myname = club_name(USER_CLUB)
        local function my(x) return USER_CLUB ~= nil and x.club == myname end
        -- CER state (race | nominees | ceremony), season, id, reveal, 0-1 to the nominees, test, trophies of the winner or a line below
        -- CERTEXT lines; CERCOLS names of the numbers; CRO like ARO, best first (nominees: alphabetical, without points)
        if AW then
            local c, LI = AW.cer, AW.league
            local team = {}
            for ci, id in pairs(TEAMID) do team[club_name(ci)] = id end
            local function days(k) local n = math.max(days_until(k), 0); return n == 0 and "today" or n == 1 and "tomorrow" or "in " .. n .. " days" end
            local function when()                                   -- the ceremony: one short line
                if not LI then return "after your last match" end
                if LI.left_all > 0 then return LI.left_all == 1 and "after your last match" or string.format("after your last match, %d to go", LI.left_all) end
                if AW.big then return "after the big final on " .. long_date(AW.big) end
                return DATA.latest < AW.cerkey and "from " .. long_date(AW.cerkey) or "soon"
            end
            local function rows(list, points)
                add("CERCOLS", "Goals", "Assists", "Rating", "Matches")
                for _, x in ipairs(list) do
                    add("CRO", my(x) and 1 or 0, photo(x.pid, x.name), x.name, x.club, team[x.club] or NAMETEAM[x.club] or 0, points and string.format("%.1f", x.score) or "",
                        x.g, x.a, string.format("%.2f", x.avg), x.app)
                end
            end
            if c then
                add("CER", "ceremony", season_label(c.season), c.season .. "#" .. c.n, c.reveal, 0, 0,
                    c.rows[1] and c.rows[1].trn or "")
                rows(c.rows, true)
            elseif AW.phase ~= "race" then
                local list, mineN = {}, {}
                for _, x in ipairs(AW.nominees) do list[#list + 1] = x end
                table.sort(list, function(x, z) return x.name < z.name end)
                for _, x in ipairs(list) do if my(x) then mineN[#mineN + 1] = x.name end end
                add("CER", "nominees", season_label(AW.season), "nominees", 0, 0, 0, "")
                add("CERTEXT", #mineN == 0 and "None of your players this time. The ranking stays secret until the ceremony."
                    or "From your club: " .. table.concat(mineN, ", ") .. ". The ranking stays secret until the ceremony.")
                add("CERTEXT", when())
                rows(list, false)
            else
                add("CER", "race", season_label(AW.season), "race", 0, LI and string.format("%.3f", LI.played / math.max(LI.need, 1)) or 0, 0, tostring(NOMINEES))
                add("CERTEXT", days(AW.nomkey))
                add("CERTEXT", LI and string.format("after league match %d of %d", LI.need, LI.total) or long_date(AW.nomkey))
                add("CERTEXT", LI and LI.left_all > 0 and string.format("%d matches to go", LI.left_all) or "at the end of the season")
                add("CERTEXT", "after your last match")
                for _, h in ipairs({ W_GOAL .. "|Goal|in every competition", W_ASSIST .. "|Assist|in every competition",
                    "x" .. W_PERF .. "|Performance|standing out in a match", "30|Trophy|up to, for the UCL" }) do add("CERHOW", h) end
                -- three cards: names to watch (A to Z), your players in the top 30, the last winner
                local function hro(x, value)
                    add("HRO", my(x) and 1 or 0, photo(x.pid, x.name), x.name, x.club, team[x.club] or NAMETEAM[x.club] or 0, value or "", x.g, x.a, string.format("%.2f", x.avg), x.app)
                end
                add("HSEASON", "cards")
                add("HAWARD", "watch", "", "Goals", "Assists", "Rating", "Matches")
                local top = {}
                for i = 1, math.min(8, #AW.nominees) do top[i] = AW.nominees[i] end
                table.sort(top, function(x, z) return x.name < z.name end)
                for _, x in ipairs(top) do hro(x) end
                add("HAWARD", "mine", "", "Goals", "Assists", "Rating", "Matches")
                for _, x in ipairs(AW.nominees) do if my(x) then hro(x) end end
                local h = history()[1]
                add("HAWARD", "last", h and season_label(h.season) or "", "Goals", "Assists", "Rating", "Matches")
                if h and h.reveal >= 11 and h.rows[1] then hro(h.rows[1]) end
            end
        end
        -- 8: Home. Boxes on the left: BOX title, tab to open, gold frame; BOXBIG / BOXTEXT / BOXBAR (0-1);
        --    BOXROW your player, player id, name, small text, value, tab to open. Then the Team of the Matchday
        add("TAB", "Home", "home")
        if AW then
            add("BOX", "Next event", AWARD_TAB, award_new() and 1 or 0)
            local c, LI = AW.cer, AW.league
            local function days(k) local n = math.max(days_until(k), 0); return n == 0 and "today" or n == 1 and "tomorrow" or "in " .. n .. " days" end
            if c and c.reveal >= 11 and c.rows[1] then
                add("BOXBIG", c.rows[1].name)
                add("BOXTEXT", "World Player of the Season")
            elseif c then
                add("BOXBIG", "The votes are in")
                add("BOXTEXT", c.reveal == 0 and "Open the ceremony" or "Continue the ceremony")
            elseif AW.phase == "race" then
                add("BOXBIG", "Nominees")
                add("BOXTEXT", days(AW.nomkey))
                if LI then
                    add("BOXTEXT", string.format("League match %d of %d", LI.played, LI.need))
                    add("BOXBAR", string.format("%.3f", LI.played / math.max(LI.need, 1)))
                end
            else
                add("BOXBIG", "Ceremony")
                if LI and LI.left_all > 0 then
                    add("BOXTEXT", LI.left_all == 1 and "after your last match" or string.format("after %d more matches", LI.left_all))
                elseif AW.big then add("BOXTEXT", "after the big final, " .. days(AW.big))
                else add("BOXTEXT", days(AW.cerkey)) end
                if LI then
                    add("BOXTEXT", string.format("League match %d of %d", LI.played, LI.total))
                    add("BOXBAR", string.format("%.3f", LI.played / math.max(LI.total, 1)))
                end
            end
        end
        do
            local function score(x) return string.format("%.0f", x.score) end
            local function rscore(x) return string.format("%.0f", x.rscore) end
            local races = {
                { "Golden Boot", gb, function(x) return x.g end }, { "Top Assists", as, function(x) return x.a end }, { "Young Player", yg, score },
                { "Keeper", by.gk, rscore }, { "Defender", by.df, rscore }, { "Midfielder", by.mf, rscore }, { "Def. Mid", by.dm, rscore } }
            local best = {}
            for t, q in ipairs(races) do                                        -- your best player in every award
                for i, x in ipairs(q[2]) do if mine(x) then best[#best + 1] = { i, t, x, q[1] }; break end end
            end
            table.sort(best, function(x, z) if x[1] ~= z[1] then return x[1] < z[1] end return x[2] < z[2] end)
            add("BOX", "Your players", best[1] and best[1][2] - 1 or 0, 0)
            add("BOXLIST", #best == 0 and (USER_CLUB and "After your first matches" or "Go to the Master League menu") or "")
            for i = 1, math.min(4, #best) do
                local q = best[i]
                add("BOXROW", 1, photo(q[3].pid, pname(q[3])), pname(q[3]), q[4], ordinal(q[1]), q[2] - 1)
            end
            add("BOX", "Leading now", 0, 0)
            add("BOXLIST", #gb == 0 and "After the first matches" or "")
            for t = 1, 4 do
                local x = races[t][2][1]
                if x then add("BOXROW", mine(x) and 1 or 0, photo(x.pid, pname(x)), pname(x), races[t][1], races[t][3](x), t - 1) end
            end
        end
        local days = matchdays()
        if not PITCH then
            add("TEXT", "normal", "The Team of the Matchday needs the new seasonawards_ui.dll (0.23).")
        elseif not USER_CLUB then
            add("TEXT", "normal", "Team of the Matchday   |   go to the Master League menu first")
        elseif #days == 0 then
            add("TEXT", "normal", "Team of the Matchday   |   after the first complete matchday of your league")
        else
            -- every matchday of the season goes to the window, which shows one at a time (arrows)
            for _, d in ipairs(days) do
                local league = league_name(d.tid):gsub("^your", "Your")
                add("PITCH", "Second best", string.format("%s, matchday %d   |   %s", league, d.round + 1,
                    d.first == d.last and long_date(d.first) or long_date(d.first) .. " - " .. long_date(d.last)))
                d.team = d.team or matchday_team(d)
                for _, k in ipairs({ "xi", "sub" }) do
                    for _, o in ipairs(d.team) do
                        local x, pl = o[k], o.place
                        if x then
                            add(k == "xi" and "SPOT" or "SUB", x.club == USER_CLUB and 1 or 0, pl[1], pl[2], pl[3], photo(x.pid, pname(x)), pname(x), club_name(x.club),
                                TEAMID[x.club] or 0, string.format("%.1f", x.rat), x.g, x.a)
                        end
                    end
                end
            end
        end
        -- 9: History. HSEASON season; HAWARD name, unit, names of the numbers; HRO like ARO, best first.
        -- The first award is the World Player; without rows its ceremony has not been held
        add("TAB", "History", "history")
        add("HISTORY")
        local steam = {}
        for ci, id in pairs(TEAMID) do steam[club_name(ci)] = id end
        for _, r in ipairs(history()) do
            add("HSEASON", season_label(r.season))
            add("HAWARD", "World Player of the Season", "points", "Goals", "Assists", "Rating", "Matches")
            if r.reveal >= 11 then
                for _, x in ipairs(r.rows) do
                    add("HRO", my(x) and 1 or 0, photo(x.pid, x.name), x.name, x.club, steam[x.club] or NAMETEAM[x.club] or 0, string.format("%.1f", x.score), x.g, x.a, string.format("%.2f", x.avg), x.app)
                end
            end
            for _, a in ipairs({ { "gb", "Golden Boot", "goals" }, { "as", "Top Assists", "assists" }, { "yg", "Best Young Player", "points" }, { "gk", "Best Goalkeeper", "points" },
                { "df", "Best Defender", "points" }, { "mf", "Best Midfielder", "points" }, { "dm", "Best Defensive Midfielder", "points" } }) do
                add("HAWARD", a[2], a[3])
                for rank = 1, 3 do
                    for _, x in ipairs(r.tops) do
                        if x.kind == a[1] and x.rank == rank then add("HRO", my(x) and 1 or 0, photo(x.pid, x.name), x.name, x.club, steam[x.club] or NAMETEAM[x.club] or 0, x.value) end
                    end
                end
            end
        end
        if CLUB.on then CLUB.push(add) end                      -- 10: My Club
    end
    local s = table.concat(L, "\n")
    UI.seasonawards_ui_set_model(s, #s)
    DIRTY = false
end

-- pop-up messages -----------------------------------------------------------
-- tab: the tab that the "Open awards" button shows (no button without it)
local function popup(id, title, text, tab)
    if not UI then return end
    local s = clean(id) .. "\t" .. clean(title) .. "\t" .. tostring(text):gsub("\t", " ")
    if tab then s = s .. "\t" .. tab end
    UI.seasonawards_ui_popup(s, #s)
end

-- automatic check -----------------------------------------------------------
local SCAN = nil                -- running memory search
local HUB_AT = nil              -- time of the last schedule bar (Master League menu)
local RETRY_AT = 0              -- after a failed search: not again before this time
local LAST_SIG = nil            -- fingerprint of the match table at the last update
local progress_n = 0

-- quick fingerprint: did anything in the match table change?
local function table_sig()
    local b = rd_keep("matches", T.mf, T.mc * MREC)
    if not b then return nil end
    local sum = 0
    for i = 0, T.mc - 1 do
        local w = ffi.cast("uint32_t*", b + i * MREC)
        sum = (sum + w[0] + w[1] * 3 + w[6] * 7 + w[7] * 11) % 9007199254
    end
    return sum .. (date_ok(T.mf + T.mc * MREC) and "+" or "")       -- "+": the table has grown
end

local function show_messages()
    if not AW or not CUR or UI.seasonawards_ui_is_open() ~= 0 then return end
    local c = AW.cer
    if c then
        if c.told_cer == 0 and c.seen_cer == 0 then
            c.told_cer = DATA.latest; write_rec(c)
            popup("ceremony" .. c.n, "The ceremony is ready", "The votes for World Player of the Season " .. season_label(c.season) ..
                " are in.\nOne winner, and the envelope is waiting.", AWARD_TAB)
        end
    elseif AW.phase == "nominees" and CUR.told_nom == 0 and CUR.seen_nom == 0 then
        CUR.told_nom = DATA.latest; write_rec(CUR)
        local myname, names = club_name(USER_CLUB), {}
        for _, x in ipairs(AW.nominees) do if USER_CLUB and x.club == myname then names[#names + 1] = x.name end end
        table.sort(names)                                            -- alphabetical: the order must not give the ranking away
        popup("nominees" .. CUR.n, "The nominees are out", #names == 0 and
            "The 30 nominees for World Player of the Season are known.\nNone of your players are nominated." or
            string.format("%d of your players %s nominated for World Player of the Season:\n%s", #names,
                #names == 1 and "is" or "are", table.concat(names, ", ")), AWARD_TAB)
    end
end

local function update_all(why)
    log(os.date("%H:%M:%S") .. " update: " .. why)
    do_refresh(); update_award(); push_model()
    LAST_SIG = T and table_sig()
    log(string.format("%s   done, latest match %s, Lua memory %d MB", os.date("%H:%M:%S"), DATA and date_text() or "-", collectgarbage and collectgarbage("count") / 1024 or -1))
end

local function push_progress()
    local pct = SCAN and SCAN.total > 0 and math.floor(100 * SCAN.done / SCAN.total) or 0
    local s = "HEADER\tWorld Season Awards\nSTATUS\tReading your career...  " .. pct .. "%"
    UI.seasonawards_ui_set_model(s, #s)
end

local function start_search()
    if SCAN then return end
    log("==== SeasonAwards " .. m.version .. "  " .. os.date("%Y-%m-%d %H:%M:%S") .. "  (search in the background)")
    SCAN = search_new()
    SCAN.t0 = os.clock()
end

local function search_work()
    local open = UI.seasonawards_ui_is_open() ~= 0
    if not scan_step(SCAN, open and 8 or 3) then
        progress_n = progress_n + 1
        if open and progress_n % 20 == 0 then push_progress() end
        return
    end
    T = search_result(SCAN)
    log(string.format("search took %.1f s, %d MB", os.clock() - SCAN.t0, SCAN.total / 1048576))
    SCAN = nil
    if T then
        update_all("first search finished"); show_messages()
    else
        status = "Could not find the tables. Is a Master League loaded?"
        log(status)
        RETRY_AT = os.clock() + 60
        push_model()
    end
end

-- the Master League menu shows the next matches (schedule bar). We only listen: no return value, nothing is changed
function m.get_stadium_name(ctx, name, id, entry)
    if not entry then return end
    local now = os.clock()
    if not HUB_AT or now - HUB_AT > 0.5 then
        ENTRIES = {}
        if PAD then UI.seasonawards_ui_allow_pad(1) end          -- a career is loaded: L3 + R3 may open the window
    end
    HUB_AT = now
    ENTRIES[#ENTRIES + 1] = { tonumber(entry.tournament_id) or -1, tonumber(entry.match_info) or -1,
        tonumber(entry.home_team) or -1, tonumber(entry.away_team) or -1 }
end

-- the team that plays in all matches on the schedule bar (nil when that is not clear)
local function bar_team()
    if #ENTRIES < 2 then return nil end
    local found = nil
    for _, t in ipairs({ ENTRIES[1][3], ENTRIES[1][4] }) do
        local all = t > 0
        for _, e in ipairs(ENTRIES) do if e[3] ~= t and e[4] ~= t then all = false end end
        if all then
            if found then return nil end                         -- two legs against the same club only
            found = t
        end
    end
    return found
end

-- a career was closed: forget everything, its memory can be reused
function m.context_reset(ctx)
    if PAD then UI.seasonawards_ui_allow_pad(0) end
    log(os.date("%H:%M:%S") .. " career closed")
    T, DATA, AW, CUR, SCAN, HUB_AT, LAST_SIG = nil, nil, nil, nil, nil, nil, nil
    RETRY_AT, MCACHE, ENTRIES = 0, {}, {}
    MY_TEAM, USER_CLUB, m.hub_failed = nil, nil, nil
    status = "Load a Master League first"
    if UI then push_model() end
end

local function hub_work()
    if not HUB_AT or os.clock() - HUB_AT < 1 then return end         -- wait until the menu is calm
    HUB_AT = nil
    local team = bar_team()
    local moved = team ~= nil and team ~= MY_TEAM
    if moved then
        log(os.date("%H:%M:%S") .. " your team: " .. team .. (MY_TEAM and " (before: " .. MY_TEAM .. ")" or ""))
        MY_TEAM = team
    end
    if tables_ok() then
        if moved or table_sig() ~= LAST_SIG then update_all(moved and "menu, your club" or "menu, new results") end
        show_messages()
    elseif os.clock() >= RETRY_AT or not m.hub_failed then
        m.hub_failed = true                                     -- until it is found
        start_search()
    end
end

function m.display_frame(ctx)
    if not UI then return end
    if WAITNAMES and DATA and T and not SCAN then
        WAITFRAMES = (WAITFRAMES or 0) + 1
        if WAITFRAMES % 60 == 0 then
            load_club_names(T, MAIN)
            if not WAITNAMES then update_award(); push_model() end
        end
    end
    while true do
        local n = UI.seasonawards_ui_poll_event(evbuf, 256)
        if n <= 0 then break end
        local ev = ffi.string(evbuf, n)
        if ev == "open" or ev == "refresh" then
            if SCAN or not tables_ok() then
                start_search(); push_progress()
            else
                update_all("window " .. ev)
            end
        elseif ev:sub(1, 7) == "reveal " then                       -- the window has already shown it: only save it
            local c, n = AW and AW.cer, tonumber(ev:sub(8)) or 0
            for _ = 1, 11 do if c and c.reveal < math.min(n, 11) then reveal_next() end end
            DIRTY = true
        elseif ev:sub(1, 4) == "tab " then
            local was = award_new()
            on_tab(tonumber(ev:sub(5)))
            if was ~= award_new() or (DIRTY and tonumber(ev:sub(5)) ~= AWARD_TAB) then push_model() end
        end
    end
    if SCAN then search_work() else hub_work() end
end

-- classic sider overlay (backup) --------------------------------------------
local function pad(s, n)
    local len = 0
    for _ in s:gmatch("[^\128-\191]") do len = len + 1 end
    if len >= n then return s end
    return s .. string.rep(" ", n - len)
end

local function ranking_text()
    local gb, as, yg = rankings()
    local L = {}
    if page == 3 then
        L[#L + 1] = "BEST YOUNG PLAYER (" .. YOUNG_AGE .. " or under when the season started)"
        L[#L + 1] = ""
        for i = 1, math.min(TOP, #yg) do
            local x = yg[i]
            L[#L + 1] = string.format("%2d. %s %s age %2d  %2dG %2dA  avg %.2f  %2d apps  score %5.1f", i,
                pad(pname(x), 24), pad(club_name(MAIN[x.pid]), 22), season_age(x.pid) or 0, x.g, x.a, x.avg, x.app, x.score)
        end
        if #yg == 0 then L[#L + 1] = "  (nothing yet)" end
    else
        local f = page == 1 and gb or as
        local key, other = page == 1 and "g" or "a", page == 1 and "a" or "g"
        L[#L + 1] = (page == 1 and "GOLDEN BOOT" or "TOP ASSISTS") .. "  -  all competitions"
        L[#L + 1] = ""
        for i = 1, math.min(TOP, #f) do
            local x = f[i]
            L[#L + 1] = string.format("%2d. %s %s %2d   (%d %s, %d apps)", i,
                pad(pname(x), 24), pad(club_name(MAIN[x.pid]), 22),
                x[key], x[other], page == 1 and "A" or "G", x.app)
        end
        if #f == 0 then L[#L + 1] = "  (nothing yet)" end
    end
    return table.concat(L, "\n")
end

-- This page is drawn by the game's own frames: a whole search in here would freeze the game. It only starts one, once per visit,
-- and it goes on piece by piece: in display_frame, or here when there is no window dll
function m.page_search(ctx)
    if SCAN then return end
    if UI then start_search(); return end
    log("==== SeasonAwards " .. m.version .. "  " .. os.date("%Y-%m-%d %H:%M:%S") .. "  (overlay page only)")
    SCAN = search_new()
    SCAN.t0 = os.clock()
end
function m.overlay_on(ctx)
    if os.time() - last_draw >= 2 and not SCAN then
        if tables_ok() then do_refresh()
        elseif os.clock() >= RETRY_AT then m.page_search(ctx)
        else status = m.NONE end
    elseif SCAN and not UI and scan_step(SCAN, 6) then
        T = search_result(SCAN)
        SCAN = nil
        if not T then RETRY_AT = os.clock() + 60 end
        do_refresh()
    end
    last_draw = os.time()                                        -- after the work, not before it
    if SCAN then status = string.format("Reading your career...  %d%%", SCAN.total > 0 and math.floor(100 * SCAN.done / SCAN.total) or 0)
    elseif not DATA and status:find("^Reading") then status = m.NONE end
    local head = "World Season Awards " .. m.version .. "   [2] Golden Boot   [3] Top Assists   [4] Best Young   [F9] refresh" ..
        (UI and "   |   Ctrl+F7 = window" or "") .. "\n"
    if not DATA then return head .. status end
    local sub = string.format("Season %s  -  latest match %s  -  %s\n\n",
        season_label(season_id(DATA.season)), date_text(), status)
    return head .. sub .. ranking_text()
end

function m.key_down(ctx, vkey)
    if vkey == 0x78 then                                        -- F9
        if not SCAN and proc then if tables_ok() then do_refresh() else m.page_search(ctx) end end
    elseif vkey == 0x32 then page = 1          -- 2 = Golden Boot
    elseif vkey == 0x33 then page = 2          -- 3 = Top Assists
    elseif vkey == 0x34 then page = 3          -- 4 = Best Young Player
    end
end

function m.init(ctx)
    ctx_ref = ctx
    local lf = io.open(ctx.sider_dir .. "seasonawards.txt", "r")                -- the log never grows large
    if lf then
        local size = lf:seek("end") or 0
        lf:close()
        if size > 100000 then lf = io.open(ctx.sider_dir .. "seasonawards.txt", "w"); if lf then lf:close() end end
    end
    proc = K.GetCurrentProcess()
    nread = ffi.new("size_t[1]")
    buf = ffi.new("uint8_t[?]", CH)
    own_range(buf, CH)
    -- our window (optional: without the dll the classic overlay page still works)
    local dir = ctx.sider_dir .. "modules\\seasonawards\\"
    DATA_DIR = dir
    local f = io.open(dir .. "seasonawards_ui.dll", "rb")
    if f then
        f:close()
        UI = ffi.load(dir .. "seasonawards_ui.dll")
        evbuf = ffi.new("char[256]")
        UI.seasonawards_ui_start(dir .. "seasonawards_ui.log")
        log("SeasonAwards " .. m.version .. ": window dll " .. ffi.string(UI.seasonawards_ui_version()) .. " loaded (Ctrl+F7)")
        local big, small = ffi.string(UI.seasonawards_ui_version()):match("^(%d+)%.(%d+)")
        local v = (tonumber(big) or 0) * 1000 + (tonumber(small) or 0)          -- 0.23 -> 23, 1.0 -> 1000
        PICS, HEADPIC, PAD, PITCH = v >= 10, v >= 11, v >= 16, v >= 23
        CLUB.on = v >= 1001
        if PITCH then UI.seasonawards_ui_team_name(0, evbuf, 256) end         -- starts reading the team list in the background
        ctx.register("display_frame", m.display_frame)
        ctx.register("get_stadium_name", m.get_stadium_name)
        ctx.register("context_reset", m.context_reset)
        -- do not listen to set_stadium / set_conditions here: v0.19.1 did and the game crashed while loading a save
    end
    ctx.register("overlay_on", m.overlay_on)
    ctx.register("key_down", m.key_down)
end

return m
