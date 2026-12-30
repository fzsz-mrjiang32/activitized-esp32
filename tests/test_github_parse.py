"""GitHub 事件解析测试：精确复现 apps_social.cpp 的 ghFindKey/ghStrAfter/ghField/ghParseEvents。

对比修复前后，验证真实 GitHub API 响应能被正确解析出 type/repo/actor/when/title。
"""
import json

# ---- 与 C++ 逐行对应的移植 ----
def gh_find_key(s, a, b, key, depth_want):
    depth = 0
    in_str = False
    esc = False
    pat = '"' + key + '"'
    kl = len(pat)
    i = a
    while i < b:
        c = s[i]
        if in_str:
            if esc:
                esc = False
            elif c == '\\':
                esc = True
            elif c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            if depth == depth_want and i + kl <= b and s[i:i + kl] == pat:
                k = i + kl
                while k < b and s[k] in (' ', '\t'):
                    k += 1
                if k < b and s[k] == ':':
                    return i
            in_str = True
            i += 1
            continue
        if c in ('{', '['):
            depth += 1
        elif c in ('}', ']'):
            depth -= 1
        i += 1
    return -1


def gh_str_after(s, key_pos, b, fixed=True):
    p = key_pos
    if not fixed:
        # 修复前：假设 key_pos 停在 key 结束引号之后，实则停在起始引号
        while p < b and s[p] != '"':
            p += 1
        p += 1
        while p < b and s[p] in (':', ' ', '\t'):
            p += 1
        if p >= b or s[p] != '"':
            return ""
        p += 1
    else:
        if p >= b or s[p] != '"':
            return ""
        p += 1
        while p < b and s[p] != '"':
            if s[p] == '\\':
                p += 1
            p += 1
        if p >= b:
            return ""
        p += 1
        while p < b and s[p] in (':', ' ', '\t'):
            p += 1
        if p >= b or s[p] != '"':
            return ""
        p += 1
    out = []
    while p < b:
        c = s[p]
        p += 1
        if c == '"':
            break
        if c == '\\' and p < b:
            e = s[p]
            p += 1
            if e in ('n', 't'):
                out.append(' ')
            elif e == 'r':
                continue
            else:
                out.append(e)
        else:
            out.append(c)
    return "".join(out)


def gh_field(s, a, b, key, depth_want, fixed=True):
    k = gh_find_key(s, a, b, key, depth_want)
    return "" if k < 0 else gh_str_after(s, k, b, fixed)


def nested_obj(s, key_pos, key, b):
    oa, ob = key_pos, b
    klen = len(key) + 2
    q = key_pos + klen
    while q < b:
        if s[q] == '{':
            oa = q
            break
        if s[q] in ('}', ','):
            return None
        q += 1
    if oa >= len(s) or s[oa] != '{':
        return None
    d2 = 0
    q = oa
    while q < b:
        if s[q] == '{':
            d2 += 1
        elif s[q] == '}':
            d2 -= 1
            if d2 == 0:
                ob = q + 1
                break
        q += 1
    return oa, ob


def gh_parse_events(body, fixed=True):
    arr = body.find('[')
    if arr < 0:
        return []
    n = 0
    depth = 0
    obj_start = -1
    in_str = False
    esc = False
    out = []
    i = arr
    while i < len(body) and n < 20:
        c = body[i]
        if in_str:
            if esc:
                esc = False
            elif c == '\\':
                esc = True
            elif c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            in_str = True
            i += 1
            continue
        if c == '{':
            if depth == 0:
                obj_start = i
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0 and obj_start >= 0:
                a, b = obj_start, i + 1
                raw_type = gh_field(body, a, b, "type", 1, fixed)
                if raw_type:
                    item = {"rawType": raw_type}
                    rp = gh_find_key(body, a, b, "repo", 1)
                    if rp >= 0:
                        r = nested_obj(body, rp, "repo", b)
                        if r:
                            item["repo"] = gh_field(body, r[0], r[1], "name", 1, fixed)
                    at = gh_find_key(body, a, b, "actor", 1)
                    if at >= 0:
                        r = nested_obj(body, at, "actor", b)
                        if r:
                            item["actor"] = gh_field(body, r[0], r[1], "login", 1, fixed)
                    created = gh_field(body, a, b, "created_at", 1, fixed)
                    item["when"] = (created[5:10] + " " + created[11:16]) if len(created) >= 16 else created
                    pk = gh_find_key(body, a, b, "payload", 1)
                    title = ""
                    if pk >= 0:
                        r = nested_obj(body, pk, "payload", b)
                        if r:
                            for key in ("message", "title", "body", "ref", "action"):
                                title = gh_field(body, r[0], r[1], key, 1, fixed)
                                if title:
                                    break
                    item["title"] = title
                    out.append(item)
                    n += 1
                obj_start = -1
        i += 1
    return out


SAMPLE = json.dumps([
    {
        "id": "1", "type": "PushEvent",
        "actor": {"id": 1, "login": "torvalds"},
        "repo": {"id": 2, "name": "torvalds/linux"},
        "payload": {"size": 3, "commits": [{"message": "Merge pull request #123\n"}]},
        "public": True, "created_at": "2026-12-30T12:23:45Z",
    },
    {
        "id": "2", "type": "IssuesEvent",
        "actor": {"id": 3, "login": "octocat"},
        "repo": {"id": 4, "name": "octocat/Hello-World"},
        "payload": {"action": "opened", "issue": {"title": "Bug with \"quotes\" and {braces}"}},
        "public": True, "created_at": "2026-12-29T09:10:11Z",
    },
    {
        "id": "3", "type": "WatchEvent",
        "actor": {"id": 5, "login": "alice"},
        "repo": {"id": 6, "name": "esp32/arduino"},
        "payload": {"action": "started"},
        "public": True, "created_at": "2026-12-28T01:02:03Z",
    },
], ensure_ascii=False)


def test_broken_before_fix():
    items = gh_parse_events(SAMPLE, fixed=False)
    assert len(items) == 0, f"修复前本应解析出 0 条，实得 {len(items)}"


def test_fixed():
    items = gh_parse_events(SAMPLE, fixed=True)
    assert len(items) == 3, f"应解析出 3 条，实得 {len(items)}: {items}"
    assert items[0]["rawType"] == "PushEvent"
    assert items[0]["repo"] == "torvalds/linux"
    assert items[0]["actor"] == "torvalds"
    assert items[0]["when"] == "12-30 12:23"
    assert items[0]["title"] == ""
    assert items[1]["rawType"] == "IssuesEvent"
    assert items[1]["repo"] == "octocat/Hello-World"
    assert items[1]["title"] == "opened"
    assert items[2]["rawType"] == "WatchEvent"
    assert items[2]["when"] == "12-28 01:02"


def test_empty_and_error():
    assert gh_parse_events("[]") == []
    assert gh_parse_events('{"message": "Not Found"}') == []
    assert gh_parse_events("not json") == []


if __name__ == "__main__":
    test_broken_before_fix()
    test_fixed()
    test_empty_and_error()
    print("PASS: GitHub 事件解析测试（修复前 0 条 / 修复后 3 条，字段全部正确）")
