#!/usr/bin/env python3
"""
Parse Ludusavi manifest.yaml and compile a compact, zlib-compressed binary database
(gamesdb.bin) plus C++ embedded header or RCDATA binary for GameSaveFinder.
"""
import os
import re
import struct
import sys
import zlib
from collections import Counter

MANIFEST_PATH = os.path.join(os.path.dirname(__file__), "manifest.yaml")
OUT_BIN = os.path.join(os.path.dirname(__file__), "..", "src", "gamesdb.zbin")


def unquote_yaml(s: str) -> str:
    s = s.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        # Decode double-quoted YAML escapes
        inner = s[1:-1]
        out = []
        i = 0
        n = len(inner)
        while i < n:
            if inner[i] == '\\' and i + 1 < n:
                nxt = inner[i + 1]
                if nxt == '"':
                    out.append('"')
                elif nxt == '\\':
                    out.append('\\')
                elif nxt == 'n':
                    out.append('\n')
                elif nxt == 't':
                    out.append('\t')
                elif nxt == 'r':
                    out.append('\r')
                elif nxt == 'u' and i + 5 < n:
                    try:
                        out.append(chr(int(inner[i + 2 : i + 6], 16)))
                        i += 6
                        continue
                    except ValueError:
                        out.append(nxt)
                elif nxt == 'x' and i + 3 < n:
                    try:
                        out.append(chr(int(inner[i + 2 : i + 4], 16)))
                        i += 4
                        continue
                    except ValueError:
                        out.append(nxt)
                else:
                    out.append(nxt)
                i += 2
            else:
                out.append(inner[i])
                i += 1
        return "".join(out)
    elif len(s) >= 2 and s[0] == "'" and s[-1] == "'":
        return s[1:-1].replace("''", "'")
    return s


def split_key_val(line: str):
    """Split a YAML mapping line 'key: val' respecting quotes."""
    in_dq = False
    in_sq = False
    esc = False
    for i, ch in enumerate(line):
        if esc:
            esc = False
            continue
        if in_dq:
            if ch == '\\':
                esc = True
            elif ch == '"':
                in_dq = False
        elif in_sq:
            if ch == "'":
                in_sq = False
        else:
            if ch == '"':
                in_dq = True
            elif ch == "'":
                in_sq = True
            elif ch == ':' and (i + 1 == len(line) or line[i + 1] in (' ', '\t')):
                return unquote_yaml(line[:i]), line[i + 1 :].strip()
    return None, None


def parse_manifest(path: str):
    """Fast streaming parser tailored to Ludusavi manifest.yaml structure."""
    games = []
    cur_game = None
    section = None  # files, installDir, steam, gog, id, registry, ...
    cur_file = None  # dict: {path, tags, oses, has_when}
    sub_section = None  # tags, when, steamExtra, gogExtra

    with open(path, "r", encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\r\n")
            if not line or line == "---":
                continue

            indent = len(line) - len(line.lstrip(" "))
            content = line[indent:]

            if indent == 0:
                if cur_game is not None:
                    games.append(cur_game)
                k, _ = split_key_val(content)
                if k is None:
                    cur_game = None
                    continue
                cur_game = {
                    "name": k,
                    "steam_id": 0,
                    "steam_extra": [],
                    "gog_id": 0,
                    "install_dirs": [],
                    "files": [],
                }
                section = None
                cur_file = None
                sub_section = None
            elif cur_game is None:
                continue
            elif indent == 2:
                k, v = split_key_val(content)
                section = k
                cur_file = None
                sub_section = None
            elif indent == 4:
                if section == "steam":
                    k, v = split_key_val(content)
                    if k == "id" and v.isdigit():
                        cur_game["steam_id"] = int(v)
                elif section == "gog":
                    k, v = split_key_val(content)
                    if k == "id" and v.isdigit():
                        cur_game["gog_id"] = int(v)
                elif section == "id":
                    k, v = split_key_val(content)
                    sub_section = k
                elif section == "installDir":
                    k, _ = split_key_val(content)
                    if k:
                        cur_game["install_dirs"].append(k)
                elif section == "files":
                    k, _ = split_key_val(content)
                    if k:
                        cur_file = {
                            "path": k,
                            "tags": set(),
                            "oses": set(),
                            "any_unrestricted_os": False,
                            "when_count": 0,
                            "cur_when_has_os": False,
                        }
                        cur_game["files"].append(cur_file)
                        sub_section = None
            elif indent == 6:
                if section == "id" and sub_section == "steamExtra":
                    if content.startswith("- "):
                        val = content[2:].strip()
                        if val.isdigit():
                            cur_game["steam_extra"].append(int(val))
                elif section == "files" and cur_file is not None:
                    k, v = split_key_val(content)
                    sub_section = k
            elif indent == 8:
                if section == "files" and cur_file is not None:
                    if sub_section == "tags" and content.startswith("- "):
                        cur_file["tags"].add(content[2:].strip())
                    elif sub_section == "when" and content.startswith("- "):
                        if cur_file["when_count"] > 0 and not cur_file["cur_when_has_os"]:
                            cur_file["any_unrestricted_os"] = True
                        cur_file["when_count"] += 1
                        cur_file["cur_when_has_os"] = False
                        rest = content[2:].strip()
                        k, v = split_key_val(rest)
                        if k == "os":
                            cur_file["oses"].add(v)
                            cur_file["cur_when_has_os"] = True
            elif indent >= 10:
                if section == "files" and cur_file is not None and sub_section == "when":
                    k, v = split_key_val(content)
                    if k == "os":
                        cur_file["oses"].add(v)
                        cur_file["cur_when_has_os"] = True

    if cur_game is not None:
        games.append(cur_game)
    return games


def is_windows_file(fobj: dict) -> bool:
    if fobj["when_count"] > 0 and not fobj["cur_when_has_os"]:
        fobj["any_unrestricted_os"] = True
    # Applicable to Windows if: no `when` block, or any `when` block has no `os` restriction, or `windows` in oses
    if fobj["when_count"] == 0 or fobj["any_unrestricted_os"] or "windows" in fobj["oses"]:
        # Still reject purely Unix/Mac paths even if unrestricted
        p = fobj["path"]
        if any(tok in p for tok in ("<xdgData>", "<xdgConfig>", "<osUserName>", "/Library/", "~/.")):
            if not any(tok in p for tok in ("<win", "<base>", "<root>", "<game>")):
                return False
        return True
    return False


# Built-in curated popular Chinese <-> English game name aliases (searchable by Chinese!)
ZH_ALIASES = {
    "Black Myth: Wukong": "黑神话：悟空",
    "Elden Ring": "艾尔登法环 老头环",
    "Hollow Knight": "空洞骑士",
    "Hollow Knight: Silksong": "空洞骑士：丝之歌",
    "Celeste": "蔚蓝",
    "ANIMAL WELL": "动物井",
    "Animal Well": "动物井",
    "DARK SOULS: REMASTERED": "黑暗之魂 重制版 黑魂1",
    "Dark Souls: Remastered": "黑暗之魂 重制版 黑魂1",
    "Dark Souls II": "黑暗之魂2 黑魂2",
    "Dark Souls II: Scholar of the First Sin": "黑暗之魂2 原罪学者 黑魂2",
    "DARK SOULS II: Scholar of the First Sin": "黑暗之魂2 原罪学者 黑魂2",
    "Dark Souls III": "黑暗之魂3 黑魂3",
    "DARK SOULS III": "黑暗之魂3 黑魂3",
    "Sekiro: Shadows Die Twice": "只狼：影逝二度",
    "Armored Core VI: Fires of Rubicon": "装甲核心6 境界天火",
    "Cyberpunk 2077": "赛博朋克2077",
    "The Witcher 3: Wild Hunt": "巫师3：狂猎",
    "Baldur's Gate 3": "博德之门3",
    "Red Dead Redemption 2": "荒野大镖客：救赎2 大表哥2",
    "Grand Theft Auto V": "侠盗猎车手5 GTA5",
    "Final Fantasy VII Remake Intergrade": "最终幻想7 重制版 FF7RE",
    "FINAL FANTASY VII REMAKE INTERGRADE": "最终幻想7 重制版 FF7RE",
    "Final Fantasy VII Rebirth": "最终幻想7 重生 FF7RB",
    "Final Fantasy XVI": "最终幻想16 FF16",
    "Final Fantasy XV": "最终幻想15 FF15",
    "Monster Hunter: World": "怪物猎人：世界 怪猎世界 MHW",
    "Monster Hunter Rise": "怪物猎人：崛起 怪猎崛起 MHR",
    "Monster Hunter Wilds": "怪物猎人：荒野 怪猎荒野",
    "Resident Evil 2": "生化危机2 重制版",
    "Resident Evil 3": "生化危机3 重制版",
    "Resident Evil 4": "生化危机4 重制版",
    "Resident Evil 7: Biohazard": "生化危机7",
    "Resident Evil Village": "生化危机8 村庄",
    "Devil May Cry 5": "鬼泣5",
    "God of War": "战神4",
    "God of War Ragnarök": "战神：诸神黄昏 战神5",
    "Ghost of Tsushima DIRECTOR'S CUT": "对马岛之魂 导演剪辑版",
    "Ghost of Tsushima": "对马岛之魂",
    "Marvel's Spider-Man Remastered": "漫威蜘蛛侠 重制版",
    "Marvel's Spider-Man 2": "漫威蜘蛛侠2",
    "The Last of Us Part I": "最后生还者 第一部 美末1",
    "The Last of Us Part II Remastered": "最后生还者 第二部 美末2",
    "Horizon Zero Dawn": "地平线：零之曙光",
    "Horizon Forbidden West": "地平线：西之绝境",
    "Death Stranding": "死亡搁浅",
    "NieR:Automata": "尼尔：机械纪元",
    "NieR Replicant ver.1.22474487139...": "尼尔：人工生命",
    "Persona 5 Royal": "女神异闻录5 皇家版 P5R",
    "Persona 4 Golden": "女神异闻录4 黄金版 P4G",
    "Persona 3 Reload": "女神异闻录3 Reload P3R",
    "Metaphor: ReFantazio": "暗喻幻想",
    "Hades": "哈迪斯 黑帝斯",
    "Hades II": "哈迪斯2 黑帝斯2",
    "Dead Cells": "死亡细胞 重生细胞",
    "Slay the Spire": "杀戮尖塔",
    "Stardew Valley": "星露谷物语",
    "Terraria": "泰拉瑞亚",
    "Palworld": "幻兽帕鲁",
    "DAVE THE DIVER": "潜水员戴夫",
    "Dave the Diver": "潜水员戴夫",
    "Dyson Sphere Program": "戴森球计划",
    "Factorio": "异星工厂",
    "Satisfactory": "幸福工厂",
    "RimWorld": "环世界 边缘世界",
    "Oxygen Not Included": "缺氧",
    "Don't Starve": "饥荒",
    "Don't Starve Together": "饥荒联机版",
    "Project Zomboid": "僵尸毁灭工程",
    "The Elder Scrolls V: Skyrim": "上古卷轴5：天际 老滚5",
    "The Elder Scrolls V: Skyrim Special Edition": "上古卷轴5：天际 特别版 老滚5",
    "Fallout 4": "辐射4",
    "Fallout: New Vegas": "辐射：新维加斯",
    "Starfield": "星空",
    "Lies of P": "匹诺曹的谎言",
    "Nioh": "仁王",
    "Nioh 2": "仁王2",
    "Wo Long: Fallen Dynasty": "卧龙：苍天陨落",
    "Sekiro": "只狼",
    "Nine Sols": "九日",
    "Ori and the Blind Forest": "奥日与黑暗森林 精灵与森林",
    "Ori and the Will of the Wisps": "奥日与萤火意志 精灵与萤火意志",
    "Cuphead": "茶杯头",
    "Undertale": "传说之下",
    "Deltarune": "三角符文",
    "OMORI": "OMORI 失忆",
    "Outer Wilds": "星际拓荒",
    "Subnautica": "深海迷航",
    "Subnautica: Below Zero": "深海迷航：零度之下",
    "No Man's Sky": "无人深空",
    "The Forest": "森林",
    "Sons of the Forest": "森林之子",
    "Valheim": "英灵神殿",
    "Enshrouded": "雾锁王国",
    "V Rising": "夜族崛起",
    "Mount & Blade II: Bannerlord": "骑马与砍杀2：霸主 骑砍2",
    "Mount & Blade: Warband": "骑马与砍杀：战团 骑砍",
    "Sid Meier's Civilization VI": "文明6",
    "Sid Meier's Civilization V": "文明5",
    "Sid Meier's Civilization VII": "文明7",
    "Stellaris": "群星",
    "Hearts of Iron IV": "钢铁雄心4 钢4",
    "Crusader Kings III": "十字军之王3 王国风云3 CK3",
    "Europa Universalis IV": "欧陆风云4 EU4",
    "Victoria 3": "维多利亚3 维3",
    "Frostpunk": "冰汽时代",
    "Frostpunk 2": "冰汽时代2",
    "Cities: Skylines": "都市：天际线",
    "Cities: Skylines II": "都市：天际线2",
    "Euro Truck Simulator 2": "欧洲卡车模拟2 欧卡2",
    "Forza Horizon 5": "极限竞速：地平线5",
    "Forza Horizon 4": "极限竞速：地平线4",
    "It Takes Two": "双人成行",
    "Split Fiction": "双影奇境",
    "A Way Out": "逃出生天",
    "Disco Elysium": "极乐迪斯科",
    "Divinity: Original Sin 2": "神界：原罪2",
    "Pathfinder: Wrath of the Righteous": "开拓者：正义之怒",
    "Dragon's Dogma 2": "龙之信条2",
    "Kingdom Come: Deliverance": "天国：拯救",
    "Kingdom Come: Deliverance II": "天国：拯救2",
    "Silent Hill 2": "寂静岭2 重制版",
    "Alan Wake 2": "心灵杀手2",
    "Control": "控制",
    "Metro Exodus": "地铁：离去",
    "Dying Light": "消逝的光芒",
    "Dying Light 2 Stay Human": "消逝的光芒2",
    "Left 4 Dead 2": "求生之路2",
    "Portal 2": "传送门2",
    "Half-Life 2": "半衰期2 半条命2",
    "Five Nights at Freddy's": "玩具熊的五夜后宫 FNAF",
    "Five Nights at Freddy's 4": "玩具熊的五夜后宫4 FNAF4",
    "Balatro": "小丑牌",
    "Vampire Survivors": "吸血鬼幸存者",
    "Brotato": "土豆兄弟",
    "Risk of Rain 2": "雨中冒险2",
    "Enter the Gungeon": "挺进地牢",
    "The Binding of Isaac: Rebirth": "以撒的结合：重生",
    "Darkest Dungeon": "暗黑地牢",
    "Darkest Dungeon II": "暗黑地牢2",
    "XCOM 2": "幽浮2",
    "Total War: WARHAMMER III": "全面战争：战锤3 全战战锤3",
    "Total War: THREE KINGDOMS": "全面战争：三国 全战三国",
    "Yakuza: Like a Dragon": "如龙7 光与暗的去向",
    "Like a Dragon: Infinite Wealth": "如龙8",
    "Yakuza 0": "如龙0",
    "OCTOPATH TRAVELER": "八方旅人 歧路旅人",
    "OCTOPATH TRAVELER II": "八方旅人2 歧路旅人2",
    "Tales of Arise": "破晓传说",
    "Dragon Quest XI S: Echoes of an Elusive Age": "勇者斗恶龙11S DQ11S",
    "Assassin's Creed Valhalla": "刺客信条：英灵殿",
    "Assassin's Creed Odyssey": "刺客信条：奥德赛",
    "Assassin's Creed Origins": "刺客信条：起源",
    "Assassin's Creed Shadows": "刺客信条：影",
    "Far Cry 5": "孤岛惊魂5",
    "Far Cry 6": "孤岛惊魂6",
    "Watch Dogs 2": "看门狗2",
    "Doom Eternal": "毁灭战士：永恒",
    "DOOM Eternal": "毁灭战士：永恒",
    "Titanfall 2": "泰坦陨落2",
    "Apex Legends": "Apex英雄",
    "BioShock Infinite": "生化奇兵：无限",
    "Dishonored": "耻辱",
    "Dishonored 2": "耻辱2",
    "Prey": "掠食",
    "Subnautica": "深海迷航",
    "Inscryption": "邪恶冥刻",
    "Rain World": "雨世界",
    "Tunic": "图尼克",
    "Fez": "菲斯",
    "Blasphemous": "渎神",
    "Blasphemous 2": "渎神2",
    "Ender Lilies: Quietus of the Knights": "终焉之莉莉 骑士寂夜",
    "Ender Magnolia: Bloom in the Mist": "终焉之玛格诺利亚",
    "Dead Space": "死亡空间",
    "Mass Effect Legendary Edition": "质量效应 传奇版",
    "Dragon Age: Inquisition": "龙腾世纪：审判",
    "Noita": "女巫 魔杖",
    "Spelunky 2": "洞穴探险2",
    "Katana ZERO": "武士零",
    "Hotline Miami": "迈阿密热线",
    "Sifu": "师父",
    "Warm Snow": "暖雪",
    "Tale of Immortal": "鬼谷八荒",
    "The Scroll of Taiwu": "太吾绘卷",
    "Amazing Cultivation Simulator": "了不起的修仙模拟器",
    "Wandering Sword": "逸剑风云决",
    "Hero's Adventure: Road to Passion": "大侠立志传",
    "Volcano Princess": "火山的女儿",
    "Touhou Mystia's Izakaya": "东方夜雀食堂",
    "Sanabi": "闪避刺客",
    "SANABI": "闪避刺客",
    "Clair Obscur: Expedition 33": "光与影：33号远征队",
    "Wuchang: Fallen Feathers": "明末：渊虚之羽",
    "Stellar Blade": "剑星",
    "Metal Gear Solid V: The Phantom Pain": "合金装备5：幻痛",
    "Detroit: Become Human": "底特律：变人",
    "Heavy Rain": "暴雨",
    "Life is Strange": "奇异人生",
    "What Remains of Edith Finch": "艾迪芬奇的记忆",
    "Firewatch": "看火人",
    "A Short Hike": "短途旅行",
    "Stray": "流浪 迷失",
    "Little Nightmares": "小小梦魇",
    "Little Nightmares II": "小小梦魇2",
    "INSIDE": "深入",
    "LIMBO": "地狱边境",
    "Gris": "格里斯",
    "Neva": "Neva",
    "Minecraft": "我的世界",
    "Factorio": "异星工厂",
    "Lethal Company": "致命公司",
    "Phasmophobia": "恐鬼症",
    "Content Warning": "内容警告",
    "R.E.P.O.": "REPO",
    "Schedule I": "Schedule I",
    "Manor Lords": "庄园领主",
    "Kenshi": "剑士",
    "Cult of the Lamb": "咩咩启示录",
    "Core Keeper": "护核纪元",
    "Necesse": "奈斯启示录",
    "Slime Rancher": "史莱姆牧场",
    "Slime Rancher 2": "史莱姆牧场2",
    "Overcooked! 2": "胡闹厨房2 分手厨房2",
    "Human: Fall Flat": "人类一败涂地",
    "Gang Beasts": "基佬大乱斗",
    "Plants vs. Zombies": "植物大战僵尸",
    "Kerbal Space Program": "坎巴拉太空计划",
    "Besiege": "围攻",
    "Teardown": "拆迁",
    "BeamNG.drive": "车祸模拟器",
    "Assetto Corsa": "神力科莎",
    "Street Fighter 6": "街头霸王6 街霸6",
    "TEKKEN 8": "铁拳8",
    "Guilty Gear -Strive-": "罪恶装备 奋战 GGST",
    "Dragon Ball: Sparking! ZERO": "龙珠 电光炸裂ZERO",
    "EA SPORTS FC 24": "EA FC 24 FIFA",
    "EA SPORTS FC 25": "EA FC 25 FIFA",
    "NBA 2K24": "NBA 2K24",
    "NBA 2K25": "NBA 2K25",
    "Grand Theft Auto: San Andreas": "侠盗猎车手 圣安地列斯",
    "Sleeping Dogs: Definitive Edition": "热血无赖 终极版",
    "Saints Row: The Third": "黑道圣徒3",
    "Just Cause 3": "正当防卫3",
    "Borderlands 2": "无主之地2",
    "Borderlands 3": "无主之地3",
    "Deep Rock Galactic": "深岩银河",
    "Helldivers 2": "绝地潜兵2 地狱潜者2",
    "Warhammer 40,000: Space Marine 2": "战锤40K：星际战士2",
    "Subnautica": "深海迷航",
    "Grounded": "禁闭求生",
    "Raft": "木筏求生",
    "Green Hell": "绿色地狱",
    "The Long Dark": "漫漫长夜",
    "7 Days to Die": "七日杀",
    "ARK: Survival Evolved": "方舟：生存进化",
    "ARK: Survival Ascended": "方舟：生存飞升",
    "Rust": "腐蚀",
    "DayZ": "DayZ",
    "Escape from Tarkov": "逃离塔科夫",
    "S.T.A.L.K.E.R. 2: Heart of Chornobyl": "潜行者2：切尔诺贝利之心",
    "Path of Exile": "流放之路",
    "Path of Exile 2": "流放之路2",
    "Grim Dawn": "恐怖黎明",
    "Last Epoch": "最后纪元",
    "Diablo II: Resurrected": "暗黑破坏神2 重制版",
    "Diablo IV": "暗黑破坏神4",
    "Hearthstone": "炉石传说",
}

ZH_LOWER = {k.lower(): v for k, v in ZH_ALIASES.items()}


def normalize_win_path(p: str) -> str:
    # Keep placeholders consistent
    return p.replace("\\", "/")


def pack_string(buf: bytearray, s: str):
    b = s.encode("utf-8")
    if len(b) > 65535:
        b = b[:65535]
    buf.extend(struct.pack("<H", len(b)))
    buf.extend(b)


def main():
    print(f"Parsing {MANIFEST_PATH}...")
    games = parse_manifest(MANIFEST_PATH)
    print(f"Total raw games in manifest: {len(games)}")

    placeholder_counts = Counter()
    kept = []
    total_files = 0
    total_installs = 0
    with_files = 0
    with_steam = 0

    for g in games:
        win_files = []
        for fobj in g["files"]:
            if not is_windows_file(fobj):
                continue
            p = normalize_win_path(fobj["path"])
            tags = fobj["tags"]
            flags = 0
            if "save" in tags or not tags:
                flags |= 1
            if "config" in tags:
                flags |= 2
            # Skip purely screenshot/cache if neither save nor config? No, Ludusavi only puts save/config/other
            win_files.append((p, flags))
            for m in re.findall(r"<[^>]+>", p):
                placeholder_counts[m] += 1

        if win_files or g["steam_id"] or g["gog_id"] or g["install_dirs"]:
            if win_files:
                with_files += 1
            if g["steam_id"]:
                with_steam += 1
            total_files += len(win_files)
            total_installs += len(g["install_dirs"])
            zh = ZH_LOWER.get(g["name"].lower(), "")
            kept.append({
                "name": g["name"],
                "zh": zh,
                "steam_id": g["steam_id"],
                "steam_extra": g["steam_extra"][:8],
                "gog_id": g["gog_id"],
                "install_dirs": g["install_dirs"][:6],
                "files": win_files[:32],
            })

    print(f"Kept games: {len(kept)} (with Windows save paths: {with_files}, with Steam ID: {with_steam})")
    print(f"Total Windows save path rules: {total_files}, installDirs: {total_installs}")
    print("Top placeholders:", placeholder_counts.most_common(20))

    # Build binary format GSFDB v1:
    # Header: "GSF1" (4 bytes) + uint32 count
    # Each game:
    #   str name
    #   str zh_alias
    #   uint32 steam_id
    #   uint32 gog_id
    #   uint8 extra_steam_count + uint32[extra_steam_count]
    #   uint8 install_dir_count + str[install_dir_count]
    #   uint8 file_count + (uint8 flags, str path)[file_count]
    raw_buf = bytearray()
    raw_buf.extend(b"GSF1")
    raw_buf.extend(struct.pack("<I", len(kept)))

    for g in kept:
        pack_string(raw_buf, g["name"])
        pack_string(raw_buf, g["zh"])
        raw_buf.extend(struct.pack("<II", g["steam_id"], g["gog_id"]))
        raw_buf.append(len(g["steam_extra"]))
        for sid in g["steam_extra"]:
            raw_buf.extend(struct.pack("<I", sid))
        raw_buf.append(len(g["install_dirs"]))
        for d in g["install_dirs"]:
            pack_string(raw_buf, d)
        raw_buf.append(len(g["files"]))
        for p, fl in g["files"]:
            raw_buf.append(fl)
            pack_string(raw_buf, p)

    compressed = zlib.compress(bytes(raw_buf), level=9)
    os.makedirs(os.path.dirname(OUT_BIN), exist_ok=True)
    # Write uncompressed size (uint32) + zlib stream
    with open(OUT_BIN, "wb") as f:
        f.write(struct.pack("<I", len(raw_buf)))
        f.write(compressed)

    print(f"Raw binary: {len(raw_buf):,} bytes ({len(raw_buf)/1024/1024:.2f} MB)")
    print(f"Compressed {OUT_BIN}: {len(compressed)+4:,} bytes ({(len(compressed)+4)/1024/1024:.2f} MB)")


if __name__ == "__main__":
    main()
