# Generates src/third_party/libjuice/patches/0004-selected-path-relayed.patch from the
# working-tree diff of the vendored libjuice tree.
#
# The patch paths are rewritten from the NimRTC-relative
# "src/third_party/libjuice/src/..." to the libjuice-relative form, so the
# artifact applies to a checkout of libjuice itself (like 0001..0003 do):
#   src/third_party/libjuice/src/include/juice/juice.h -> include/juice/juice.h
#   src/third_party/libjuice/src/src/agent.c           -> src/agent.c
#
# The diff is taken against the NimRTC repository's HEAD, so it describes the
# DELTA introduced by the relay-verdict work on top of the tree as it stands
# after PR #34 (TURN over TCP), PR #50 (0001-so-reuseaddr), PR #139
# (0002-turn-tls-transport) and PR #171 (0003-turn-allocation-failure-reason).
# It does not apply to a pristine upstream checkout.
#
# NOTE: this patch carries BOTH halves of the change:
#   * the new seam (juice_is_selected_path_relayed), which upstream libjuice
#     does not have, and
#   * the atomic snapshot it reads, without which the verdict races the ICE
#     thread appending to agent->remote.candidates.
#
# The snapshot half is not cosmetic: the seam is read from the host's stats
# thread, and computing the verdict on the reader's side would mean walking
# the candidate list that the ICE thread mutates under its own lock.  The
# verdict is therefore computed by the writer (the ICE thread, and the
# application thread when it installs a remote description) and published
# through an atomic the reader loads once.
#
# The diff is taken against the commit that precedes the seam, so it
# covers both halves at once.  `$BaseCommit` is that commit: the one
# that last touched the vendored tree BEFORE the relay-verdict work.
# Bump it when a later patch is layered on top of this one.

$ErrorActionPreference = 'Stop'

$repo    = Split-Path -Parent $PSScriptRoot
$outFile = Join-Path $repo 'src/third_party/libjuice/patches/0004-selected-path-relayed.patch'

# The tree as it stands after 0003-turn-allocation-failure-reason, i.e.
# before the relay-verdict seam was added.
$BaseCommit = '4410d6f8'

# The patch file itself lives inside the directory being diffed, so it
# has to be excluded: otherwise the generator would fold the previous
# run's output into the next one.
$lines = & git -C $repo diff --src-prefix=a/ --dst-prefix=b/ $BaseCommit -- src/third_party/libjuice/ ':(exclude)src/third_party/libjuice/patches'
if ($LASTEXITCODE -ne 0) { throw 'git diff failed' }

$diff = ($lines -join "`n") + "`n"

# Strip the NimRTC-relative prefix so the paths are libjuice-relative.
$diff = $diff.Replace('a/src/third_party/libjuice/src/', 'a/')
$diff = $diff.Replace('b/src/third_party/libjuice/src/', 'b/')
$diff = $diff.Replace('diff --git a/src/third_party/libjuice/src/', 'diff --git a/')
$diff = $diff.Replace('diff --git b/src/third_party/libjuice/src/', 'diff --git b/')

$header = @'
From: NimRTC contributors <bot@nimrtc.local>
Subject: [PATCH] libjuice: the selected path can be asked whether it is relayed

Upstream base commit: 77daa8befd828046169adbb012d8de928bfdcdd4

Applies on top of: the NimRTC libjuice tree after PR #34 (TURN over TCP,
which added src/turn_tcp.c), PR #50 (0001-so-reuseaddr), PR #139
(0002-turn-tls-transport) and PR #171 (0003-turn-allocation-failure-reason).
It does not apply to a pristine upstream checkout.

The *path* is not the pair.  A nominated pair can name two "host" ends
while the bytes still cross a relay allocation -- that happens when the
peer sends its checks through its own relay allocation: those checks
arrive from the relay's transport address, the agent has not yet learned
the peer's candidate list, and it records that address as a
peer-reflexive candidate.  A peer-reflexive candidate outranks a relay
candidate (RFC 8445 5.1.2.1: 110 vs 0), so the agent nominates a pair
whose two ends both read "host" while the media crosses the relay.

The truth about the path lives in the entry that carries the traffic:
agent_send() reads agent->selected_entry to decide between the relay and
the direct path.  This patch adds the same answer as a read function:

  juice_is_selected_path_relayed(juice_agent_t *agent)

which returns 1 when the selected entry goes through our own relay
allocation, 0 when it does not, and a negative value when there is no
selected path yet (JUICE_ERR_NOT_AVAIL).

It also answers the second way a path can be relayed: we send straight to
the peer's relay allocation (the peer advertised it as a relay
candidate), so our own relay is not involved but the bytes still cross a
TURN server.  That case is detected by comparing the selected entry's
address against the peer's relay candidates.

The verdict is a *snapshot*, not a computation on the reader's side.
Computing it in the read function would mean walking
agent->remote.candidates, and this function is called from the host's
*stats* thread while the ICE thread may be appending to that list
(every inbound STUN message naming an unknown address adds a
peer-reflexive candidate).  Without the snapshot the scan raced that
append -- the count could change between the loop bound and the element
reads, and the verdict could flap.

So the verdict is computed by the writer -- the ICE thread, and the
application thread when it installs a remote description -- and published
through agent->selected_path_relayed, an atomic the reader loads once.
The writer takes conn_lock() around the scan, which is where every
mutation of the candidate list already happens; conn_lock() is recursive
in both concurrency modes, so taking it there is safe even when the
caller already holds it.

Upstream libjuice: https://github.com/paullouisageneau/libjuice

'@

Set-Content -Path $outFile -Value ($header + $diff) -NoNewline -Encoding utf8
Write-Host "wrote $outFile"
