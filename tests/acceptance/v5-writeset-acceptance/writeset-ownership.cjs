// 写集归属判据（共享实现）—— 切片 v1-writeset-session-isolation
//
// ── 它回答什么问题 ───────────────────────────────────────────────
//
// 写集边界判据问的是「**本片**改了哪些文件，有没有跑出写集」。
// 但工作区未提交差异（`git diff HEAD`）与未跟踪文件
// （`git ls-files --others`）读的是**整个仓库的工作区**，不是「本片的改动」。
//
// 当**第二个 agent 在同一个工作区里干活**时，它未提交的文件会落进
// **每一个**切片的改动清单 → 落在写集外 → **越界** → 假红。
//
// 实测（2026-12-07）：另一个 agent 的 12 个未提交文件，让
// `v1-video-processing` 从 0 条越界变成 12 条越界 —— 而那 12 个文件
// 一个都不是本片的。
//
// 本模块给出**归属**判据：一个未提交的文件是不是**本片**的改动。
//
// ── 三种情况 ─────────────────────────────────────────────────────
//
// | 情况                              | 归属     | 处理                       |
// |-----------------------------------|----------|----------------------------|
// | 落在本片写集里，且不落在别的片写集里 | 本片     | 计入 `changed`             |
// | 落在**别的**片 `T` 的写集里          | `T` 的    | **不计入** 本片的 `changed` |
// | **不落在任何**片的写集里             | 无人认领 | **计入** `changed`         |
//
// 第三行是关键：判据**不能因为「不认识」就把文件放过**。一个改了
// `docs/plan/随便一个文件.md` 的 agent，它的改动仍然必须被判成越界。
//
// ── 「别的片的写集」从哪来 ───────────────────────────────────────
//
// 从切片规格的「范围」小节**解析**：`specs/slices/<id>.md` 的
// `## 范围`（或 `## Scope`）小节里反引号包着的路径。
//
// 仓库里已经有同一形状的先例（归属判据不是新发明）：
//   - `tests/acceptance/v4-d4-camera-hotplug/acceptance.test.cjs`
//     的 `sliceOwnedPrefix(id)` + `ownedByThisSlice(f)`；
//   - `tests/acceptance/v1-macos-install-proof/acceptance.test.cjs`
//     的注释「工作区是**共享**的：别的片也在同一个工作区里改文件」。
//
// ── 为什么不用「把别人的路径加进 allow 清单」这种做法 ──────────────
//
// 那只把**这一次**的误伤合法化，判据的漏洞还在 —— 下一个 agent 改别的
// 文件时照样误伤。ADR-076 明确写了这条禁令：
//
//   「**不做** 在各套件的 allow 清单里加事务性文档路径（把误伤合法化，
//     漏洞还在）」
//
// 归属判据不需要知道任何具体路径，换一个 agent、换一批文件都不必改判据。
'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const BACKTICK = String.fromCharCode(96);

// ---------------------------------------------------------------------------
// 规格「范围」小节 → 路径
// ---------------------------------------------------------------------------

/**
 * 读一份切片规格的「范围 / Scope」小节，返回里面反引号包着的路径。
 *
 * 「范围」小节是规格里声明「本片改哪些地方」的地方 —— 写集判据与它
 * 本来就是同一口径，所以拿它当归属的来源，不引入第二份独立清单。
 *
 * 解析不出来（小节不存在、路径一个都没有）→ 返回 null，调用方退回当前
 * 行为（= 今天的行为，不更差），**不**抛异常。
 *
 * @param {string} root 仓库根目录
 * @param {string} sliceId 切片 id（对应 `specs/slices/<id>.md`）
 * @returns {string[] | null} 路径前缀列表；null 表示「没有可解析的范围」
 */
function specScopePaths(root, sliceId) {
    const spec = path.join(root, 'specs', 'slices', `${sliceId}.md`);
    if (!fs.existsSync(spec)) return null;

    let text;
    try {
        text = fs.readFileSync(spec, 'utf8');
    } catch {
        return null;
    }

    // 「## 范围」/「## Scope」小节：标题到下一个同级标题为止。
    const head = /^##+[ \t]*(范围|Scope)[ \t]*$/m.exec(text);
    if (!head) return null;
    const rest = text.slice(head.index + head[0].length);
    const next = /^##+[ \t]/m.exec(rest);
    const body = next ? rest.slice(0, next.index) : rest;

    // 规格里列路径有两种写法：
    //   - 反引号包着：`` `src/modules/video_source/**` ``（多数规格）；
    //   - 裸路径：列表项 `- src/modules/video_source/src/video_source.cpp`
    //     （`v1-video-processing` 等若干规格是这种）。
    // 两种都要认 —— 只认一种会让那些规格的切片**认领不到自己的文件**，
    // 归属过滤对它们**完全失效**（退回今天的行为，不更差，但也没修好）。
    const candidates = [];

    // **只读**的条目不是「本片认领的路径」 —— 规格里写
    // 「只读 `src/`」「**不做** 改 `src/`」是在说「本片**不**碰它」。
    // 把它当成认领会让本片**认领整个 src/**，于是别人的改动全被算成
    // 本片的 —— 归属过滤反而帮了倒忙。
    //
    // 「不许修改」也必须命中：`不许改` **不是** `不许修改` 的子串，
    // 少了它，`v5-writeset-acceptance` 的「范围」小节里那句
    // 「项目禁区写着『不许修改 `tests/acceptance/**`』」会被当成认领 ——
    // 于是 v5 认领了**整个**验收目录，别人的验收改动全被算成 v5 的。
    const READ_ONLY = /(只读|不改|不碰|不许改|不许修改|不修改|禁止修改|不得改|read-only|readonly)/i;

    // 两种写法都要认 —— 只认一种会让那些规格的切片**认领不到自己的文件**，
    // 归属过滤对它们**完全失效**（退回今天的行为，不更差，但也没修好）：
    //   - 反引号包着：`` `src/modules/video_source/**` ``（多数规格）；
    //   - 裸路径：列表项 `- src/modules/video_source/src/video_source.cpp`
    //     （`v1-video-processing` 等若干规格是这种）。
    //
    // 逐行扫（不是整段扫）：反引号里的路径可能在**只读**行上。
    //
    // **只读标记可能落在上一行** —— 规格里的句子会折行：
    //
    //     **关于越界改别的片的验收文件**：nimrtc 的项目禁区写着「不许修改
    //     `tests/acceptance/**`（除非对应切片规格一起改并重新 freeze）」。
    //
    // 「不许修改」在上一行，路径在下一行。逐行判会漏掉标记 → 认领整个
    // `tests/acceptance/` → 别人的验收改动全被算成这片的。
    //
    // 所以标记**向前看一行**：本行或上一行有只读标记，本行就不算认领。
    // 向前看一行是安全的 —— 上一行的只读标记只可能作用于本行的路径
    // （规格的「范围」小节是列表，不是散文）。
    const lines = body.split('\n');
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        const prev = i > 0 ? lines[i - 1] : '';
        if (READ_ONLY.test(line) || READ_ONLY.test(prev)) continue;

        const ticked = new RegExp(BACKTICK + '([^' + BACKTICK + ']+)' + BACKTICK, 'g');
        let m;
        while ((m = ticked.exec(line)) !== null) candidates.push(m[1].trim());

        // 裸路径：行首的列表项（`- ` / `* `），取第一段「像路径」的词。
        // 后面可能跟着说明文字（`—— 某某` / `（某某）`），所以按空白切，
        // 只取第一段候选。
        const item = /^\s*[-*+]\s+(.+)$/.exec(line);
        if (item) {
            const first = item[1].trim().split(/\s+/)[0];
            if (first) candidates.push(first);
        }
    }

    const found = [];
    for (const raw of candidates) {
        // 规格里反引号包着的路径常常**后面紧跟着中文说明**：
        //   `` `src/modules/bwe/src/bwe.cpp`（改：阈值判定改用窗口化丢包率）``
        // 整个被反引号包起来，所以正则抓到的是「路径 + 说明」。
        //
        // 路径本身**不含非 ASCII 字符**，说明文字是中文 —— 所以按第一段
        // 非 ASCII 切出来就是路径。
        const ascii = raw.trim().match(/^[\x20-\x7E]+/);
        const token = ascii ? ascii[0].trim() : raw.trim();
        if (!token) continue;

        // 裸路径那一路抓到的词可能**还带着反引号** —— 例如
        // `- `src/foo.cpp`（说明）` 的首段是 `` `src/foo.cpp`（说明）``。
        // 去掉首尾的反引号再判。
        const unquoted = token.replace(/^`+/, '').replace(/`+$/, '').trim();
        const useToken = unquoted || token;

        // 只要看起来像**路径**的：含斜杠，或以常见文件后缀结尾。
        // 规格里也会写 `ADR-075` 这样的编号、`` `int` `` 这样的类型名 ——
        // 那些不是路径，认领它们只会让归属判据误判。
        if (!useToken.includes('/') && !/\.(md|hpp|cpp|h|cc|c|txt|yaml|yml|json|cmake)$/i.test(useToken)) {
            continue;
        }
        // 去掉行尾的标点（`/`、`、`、`。`）与 markdown 强调符号。
        const clean = useToken.replace(/[、。，,.;:`*]+$/, '');
        // A bare top-level directory token (`src/`, `tests/`, `docs/`)
        // in prose is NOT a claim on the whole tree: e.g. the sentence
        // 「『无人认领』的 `src/` 改动照旧计入」is describing the rule,
        // not claiming src/. pathMatcher would turn `src` into a prefix
        // claim over the entire source tree (every file "mine"), which
        // disables attribution filtering. A real claim names at least
        // two path components (`src/modules/...`) or a file.
        //
        // "or a file" is the part this guard used to miss: it dropped
        // *every* slash-free token, including concrete **root-level
        // files** — `CMakePresets.json`, `CHANGELOG.md`, `CMakeLists.txt`.
        // C9's scope section lists `CMakePresets.json` (it adds the
        // `ios-arm64` preset), so the file was silently unowned, and the
        // working-tree change to it then became "unattributed" → counted
        // against every unrelated slice as an out-of-scope write. That is
        // the opposite of the guard's intent: a token with a file
        // extension is a concrete file claim, and pathMatcher's exact-or-
        // prefix semantics keeps it from swallowing a tree.
        const noTrailSlash = clean.replace(/\/+$/, '');
        const looksLikeFile = /\.[A-Za-z0-9]+$/.test(noTrailSlash);
        if (!noTrailSlash.includes('/') && !looksLikeFile) continue;
        if (clean) found.push(clean);
    }
    return found.length ? [...new Set(found)] : null;
}

/**
 * 把一个路径模式编译成匹配器。
 *
 * 语义（刻意保守，宁可「认领不到」也不「错误认领」）：
 *   - 结尾是 `/` → 前缀匹配（目录）；
 *   - 含 `*` → glob 风格（只支持 `*`，不支持 `?` 与 `[]`）；
 *   - 含 `**` → 任意深度前缀；
 *   - 否则 → 精确路径，或该路径**之下**的文件（目录前缀）。
 *
 * 认领**错**了比认领**不到**危险得多：认领错 = 真越界被放过；
 * 认领不到 = 落回「无人认领」= 照旧参与越界检查（安全的失败方向）。
 */
function pathMatcher(pattern) {
    const p = pattern.replace(/\\/g, '/');
    // 去掉尾部的 `/**` —— 它与目录前缀同义。
    const norm = p.replace(/\/\*\*$/, '').replace(/\/$/, '');
    const hasGlob = norm.includes('*');

    if (hasGlob) {
        const rx = norm
            .split('*')
            .map((part) => part.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'))
            .join('[^/]*');
        // `a/**/b` 里的 `**` 已在上面按 `*` 处理过一次；再补一条
        // 「中间任意深度」的匹配。
        const rx2 = rx.replace(/\[\^\/\]\*\\\/\[\^\/\]\*/g, '(?:[^/]+/)*[^/]*');
        const re = new RegExp(`^${rx2}$`);
        return (f) => re.test(f.replace(/\\/g, '/'));
    }

    if (norm === '') return () => false;
    return (f) => {
        const file = f.replace(/\\/g, '/');
        return file === norm || file.startsWith(`${norm}/`);
    };
}

// ---------------------------------------------------------------------------
// 版本计划 → 路径
// ---------------------------------------------------------------------------

/**
 * 读一份版本计划（`versions/plan-*.json`），返回「切片 id → 写集路径」。
 *
 * ## 为什么这是第二个归属来源
 *
 * 规格的「范围」小节不是写集的**唯一**权威出处。仓库里至少有两份
 * 规格自己这么说：
 *
 *   - `specs/slices/v1-gm-srtp-backend.md:237` ——
 *     「只读 `versions/plan-1795166129234.json` — 版本计划（**写集的出处**）」
 *   - `specs/slices/v1-gm-srtp-negotiation.md:128` —— 同一句
 *
 * 也就是说，**版本计划才是写集的正本**，规格的「范围」小节是它的**转述**。
 * 只认转述就会漏掉转述里没提到的路径 —— 实测：
 *
 *   - `versions/plan-1796184654851.json` 本身**没有任何切片认领**
 *     （计划的「范围」只在正文里提了一句「只读」，不是「可写」）；
 *   - `src/modules/rtp/**` 里的 R4 stream-id 工作同理。
 *
 * 归属判据只认转述时，这些文件就成了「无人认领」→ 照旧计入本片 →
 * **每一个**切片都因它判红。而它们**确实**属于某个切片 —— 计划里写着。
 *
 * ## 为什么不是「照抄计划」
 *
 * 计划的 `writes` 数组是**写集**（本片可以改哪些路径），不是**归属**
 * （本片认领哪些路径）。二者在这里恰好重合：本片的 `writes` 就是本片
 * 的路径。但计划里也有一批切片 `writes` 为空（`v4-production-readiness`、
 * `v3-dav1d-default-posture`、`v2-svt-av1-roundtrip`、`v1-4x-parallel-enablement`
 * —— 实测这四片的 `writes` 都是 `[]`），它们不因此认领任何东西。
 *
 * @param {string} root 仓库根目录
 * @returns {Map<string, string[]>} 切片 id → 写集路径列表
 */
function versionPlanWrites(root) {
    const dir = path.join(root, 'versions');
    const out = new Map();
    if (!fs.existsSync(dir)) return out;

    let files;
    try {
        files = fs.readdirSync(dir).filter((f) => /^plan-.*\.json$/.test(f));
    } catch {
        return out;
    }

    for (const name of files.sort()) {
        let plan;
        try {
            plan = JSON.parse(fs.readFileSync(path.join(dir, name), 'utf8'));
        } catch {
            // 计划文件读不动 → 这一份不参与归属（退回其它来源，不更差）。
            continue;
        }
        for (const version of plan.versions || []) {
            for (const slice of version.slices || []) {
                if (!slice || !slice.id) continue;
                const writes = Array.isArray(slice.writes) ? slice.writes : [];
                if (!writes.length) continue;
                const list = out.get(slice.id) || [];
                list.push(...writes);
                out.set(slice.id, list);
            }
        }
    }
    for (const [id, list] of out) out.set(id, [...new Set(list)]);
    return out;
}

/**
 * 一份版本计划文件**归谁** —— 按「哪一片的条目变了」判。
 *
 * ## 为什么需要单独一条
 *
 * 版本计划文件本身不在任何切片的 `writes` 里（计划记的是「本片改哪些
 * **源码**路径」，不是「本片改计划本身」），规格里也只把它标成「只读」。
 * 于是它成了「无人认领」的文件 → 照旧计入**每一个**切片 → 每个切片都
 * 因它判红。
 *
 * 但改计划**就是**治理动作：某片把自己的写集登记进计划、或把某片的状态
 * 从 draft 翻成 integrated，改的是那条片目的条目。归属应当跟着条目走。
 *
 * ## 判据
 *
 * 把工作区的计划与 `HEAD` 的计划逐片对比，**条目变了**的那几片就是这份
 * 文件的归属。确定性：给定同一棵树与同一历史，结果一致。
 *
 * ## 保守方向
 *
 * - 计划文件在 `HEAD` 里**不存在**（新建的）→ 不认领任何片（退回「无人
 *   认领」= 照旧计入 = 安全的失败方向）。
 * - 计划读不动 → 同上。
 *
 * @param {string} root 仓库根目录
 * @param {string} relPath 计划文件相对路径，如 `versions/plan-1796184654851.json`
 * @returns {string[]} 认领它的切片 id
 */
function planFileOwners(root, relPath) {
    const git = (args) => {
        const r = spawnSync('git', args, { cwd: root, encoding: 'utf8' });
        if (r.status !== 0) return null;
        return r.stdout || '';
    };

    const headText = git(['show', `HEAD:${relPath}`]);
    if (headText === null) return [];

    let work;
    let head;
    try {
        work = JSON.parse(fs.readFileSync(path.join(root, relPath), 'utf8'));
        head = JSON.parse(headText);
    } catch {
        return [];
    }

    /** 计划 → { slice id → 该片目的稳定序列化 } */
    const entries = (plan) => {
        const out = new Map();
        for (const version of (plan && plan.versions) || []) {
            for (const slice of version.slices || []) {
                if (!slice || !slice.id) continue;
                out.set(slice.id, JSON.stringify(slice));
            }
        }
        return out;
    };

    const a = entries(head);
    const b = entries(work);
    const ids = new Set([...a.keys(), ...b.keys()]);
    const changed = [];
    for (const id of ids) {
        if (a.get(id) !== b.get(id)) changed.push(id);
    }
    return changed.sort();
}

// ---------------------------------------------------------------------------
// 归属索引
// ---------------------------------------------------------------------------

/**
 * 建一张「文件 → 归属切片」的索引。
 *
 * 索引有**两个**来源：
 *
 *   1. 每份切片规格的「范围」小节（转述）；
 *   2. 每份版本计划的 `writes` 数组（正本 —— 见 `versionPlanWrites` 的注释）。
 *
 * 规格的 id 与验收套件的 id 同名，所以「某个套件」↔「某份规格」是一一
 * 对应的；计划里也用同一套 slice id。
 *
 * @param {string} root 仓库根目录
 * @param {string[]} sliceIds 要纳入索引的切片 id
 * @returns {{ owners: Array<{id: string, match: (f: string) => boolean}>,
 *             unmatched: string[] }}
 */
function buildOwnershipIndex(root, sliceIds) {
    const owners = [];
    const unmatched = [];
    const planWrites = versionPlanWrites(root);

    for (const id of sliceIds) {
        const specPaths = specScopePaths(root, id);
        const planPaths = planWrites.get(id) || [];
        const paths = [...new Set([...(specPaths || []), ...planPaths])];
        if (!paths.length) {
            unmatched.push(id);
            continue;
        }
        const matchers = paths.map(pathMatcher);
        owners.push({
            id,
            match: (f) => matchers.some((m) => m(f)),
        });
    }
    return { owners, unmatched };
}

/**
 * 一个文件属于哪个切片。
 *
 * @param {{owners: Array<{id: string, match: (f: string) => boolean}>}} index
 * @param {string} file
 * @returns {string[]} 认领它的切片 id（可能多个，也可能一个都没有）
 */
function ownersOf(index, file) {
    return index.owners.filter((o) => o.match(file)).map((o) => o.id);
}

/**
 * 把**本片自己**的写集也算进「本片的写集」里。
 *
 * 为什么需要这一层：归属索引的来源是**规格的「范围」小节**，而规格的
 * 「范围」不一定列全了 —— 有的切片只在**验收文件**的 allow 清单里写了
 * 自己的写集（`WRITE_SETS` 注册表里的那 5 个切片就是这种）。
 *
 * 不补这一层会出这样的事：兄弟片的规格范围写得很宽（`src/engine/**`），
 * 把本片的文件也认领了 → 本片的文件同时被认领 → 归属过滤**保留**它 →
 * 它仍然进越界检查 → 本片自己的改动被判成越界。
 *
 * 补上之后：本片的文件被本片认领 → **永远保留**在改动清单里 → 本片
 * 自己的越界照旧被拦下，而别人的改动照样被剔掉。
 *
 * @param {string} sliceId 本片 id
 * @param {string[]} allowPaths 本片的 allow 清单（来自 WRITE_SETS 或套件内联）
 * @returns {{ match: (f: string) => boolean }}
 */
function selfOwnership(sliceId, allowPaths) {
    const matchers = (allowPaths || []).map(pathMatcher);
    return {
        id: sliceId,
        match: (f) => matchers.some((m) => m(f)),
    };
}

// ---------------------------------------------------------------------------
// 与写集判据的接口
// ---------------------------------------------------------------------------

/**
 * 把「工作区里属于别的片的改动」从本片的改动清单里剔出去。
 *
 * **只剔「明确属于别的片」的文件**：
 *   - 别的片认领了、且本片没认领 → 剔掉（那是别人的活）；
 *   - 本片也认领 → **保留**（两片写集重叠时，本片自己的越界仍要报）；
 *   - 没人认领 → **保留**（照旧参与越界检查）。
 *
 * 保留的那两类正是「真越界」可能出现的地方 —— 归属过滤**不放宽**
 * 越界检查的强度。
 *
 * @param {string[]} files 本片的候选改动（工作区 + 未跟踪）
 * @param {string} sliceId 本片 id
 * @param {{owners: Array<{id: string, match: (f: string) => boolean}>}} index
 * @param {string[]} [ownAllow] 本片自己的 allow 清单（可选）。给了它，
 *        本片的文件就**永远**算本片的（不被兄弟片抢走）。
 * @returns {{ kept: string[], dropped: string[] }}
 */
function attributeToSlice(files, sliceId, index, ownAllow) {
    // A5 decoupling: attribution ("mine") is derived ONLY from the
    // independent ownership index (slice specs' Scope sections +
    // version-plan `writes`), never from the judged slice's own
    // allow list. Letting the subject supply `ownAllow` meant the
    // judged party could widen its own attribution (its files are
    // then always "mine", hence always kept and judged against an
    // allow list it also supplied). `ownAllow` is accepted for
    // call-site compatibility and deliberately ignored.
    void ownAllow;
    const kept = [];
    const dropped = [];
    for (const f of files) {
        const owners = ownersOf(index, f);
        const mine = owners.includes(sliceId);
        const theirs = owners.some((o) => o !== sliceId);
        // 「明确是别人的」且「不是我的」→ 剔掉。
        if (theirs && !mine) dropped.push(f);
        else kept.push(f);
    }
    return { kept, dropped };
}

/**
 * 把**版本计划文件**的归属接进索引。
 *
 * 计划文件不在任何切片的 `writes` 里（见 `planFileOwners` 的注释），
 * 所以它必须**单独**认领：按「哪一片的条目变了」判。
 *
 * 这一步要访问 git（比 `HEAD` 的计划）所以它不在 `buildOwnershipIndex`
 * 里 —— 那个函数是纯文件读取，调用方（`collectSliceChanges`）本来就在
 * 跑 git 命令。
 *
 * @param {string} root 仓库根目录
 * @param {{owners: Array<{id: string, match: (f: string) => boolean}>}} index
 * @returns {string[]} 被认领的计划文件相对路径
 */
function claimPlanFiles(root, index) {
    const dir = path.join(root, 'versions');
    if (!fs.existsSync(dir)) return [];

    let files;
    try {
        files = fs.readdirSync(dir).filter((f) => /^plan-.*\.json$/.test(f));
    } catch {
        return [];
    }

    const claimed = [];
    for (const name of files.sort()) {
        const rel = `versions/${name}`;
        const owners = planFileOwners(root, rel);
        if (!owners.length) continue;
        claimed.push(rel);
        // 改了几片的条目，那几片都认领这份计划 —— 共同的治理动作，
        // 谁都不该因为它被判越界。
        for (const id of owners) {
            index.owners.push({
                id,
                match: (f) => f === rel,
            });
        }
    }
    return claimed;
}

module.exports = {
    specScopePaths,
    versionPlanWrites,
    planFileOwners,
    pathMatcher,
    buildOwnershipIndex,
    ownersOf,
    selfOwnership,
    attributeToSlice,
    claimPlanFiles,
};
