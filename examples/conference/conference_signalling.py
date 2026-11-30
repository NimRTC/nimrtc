#!/usr/bin/env python3
"""Room-hub signalling glue for the multi-party conference sample.

The reference signalling service (``examples/remote-desktop/signalling.py``)
is a *pairing* service: one room, one device, one viewer.  A conference is
N members in one room forming a full mesh, so the room semantics live here
in the sample's glue layer (spec v5-n6-conference-sample, design choice 3).
The WebSocket + JSON protocol stack is reused as-is: this script imports
``wsproto.py`` from the read-only remote-desktop example and speaks the
same newline-free JSON-over-WebSocket dialect the sample's C++ side uses.

Roles:

  --hub   A WebSocket room-hub server.  N members join a room by name;
          each gets a stable index in arrival order (the host, joining
          first, is index 0).  Once the room is full the hub fans out
          offer / answer / candidate messages between every pair, and it
          broadcasts ``peer_left`` on a disconnect so the survivors can
          reflect partial failure in their summaries.

The glue never touches media: offer/answer/candidate are opaque strings
that are relayed verbatim between the addressed pair.

Run:

  python examples/conference/conference_signalling.py --hub --port 9876
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import os
import sys
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "remote-desktop"))

import wsproto  # noqa: E402  (path shim above)

logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] conference-signalling: %(message)s")
logger = logging.getLogger("conference-signalling")


class Room:
    """One named room: a stable-index member table plus a size."""

    def __init__(self, name: str, size: int) -> None:
        self.name = name
        self.size = size                     # fixed by the first member (host)
        self.members: Dict[int, str] = {}    # index -> peer_id
        self._ready_sent = False

    def next_index(self) -> int:
        i = 0
        while i in self.members:
            i += 1
        return i


class RoomHub:
    """Room semantics on top of the WebSocket transport.

    ``handle(peer_id, message)`` mirrors ``SignallingService.handle``:
    it returns ``(target_peer_id, outbound_message)`` pairs for the
    server to write.
    """

    def __init__(self) -> None:
        self._rooms: Dict[str, Room] = {}
        self._peer_room: Dict[str, str] = {}     # peer_id -> room name
        self._peer_index: Dict[str, int] = {}    # peer_id -> index
        self._peer_seq = 0

    def _next_peer_id(self) -> str:
        self._peer_seq += 1
        return f"conf-{self._peer_seq:04d}"

    # ---- the router -----------------------------------------------------

    def handle(self, peer_id: str, message: Dict) -> List[Tuple[str, Dict]]:
        mtype = message.get("type")
        if not isinstance(mtype, str):
            return [(peer_id, self._error("bad_request", "missing 'type' field"))]
        handler = getattr(self, f"_on_{mtype}", None)
        if handler is None:
            return [(peer_id, self._error("unknown_type", f"unknown message type '{mtype}'"))]
        return handler(peer_id, message)

    def disconnect(self, peer_id: str) -> List[Tuple[str, Dict]]:
        """Forget a member and tell the room the peer left."""
        room_name = self._peer_room.pop(peer_id, None)
        if room_name is None:
            return []
        index = self._peer_index.pop(peer_id, 0)
        room = self._rooms.get(room_name)
        if room is None:
            return []
        room.members.pop(index, None)
        if not room.members:
            self._rooms.pop(room_name, None)
        return [(m, {"type": "peer_left", "index": index, "peers": room.size}) for m in room.members.values()]

    # ---- message handlers -----------------------------------------------

    def _error(self, code: str, message: str) -> Dict:
        return {"type": "error", "code": code, "message": message}

    def _on_join(self, peer_id: str, message: Dict) -> List[Tuple[str, Dict]]:
        room_name = str(message.get("room", ""))
        peers = int(message.get("peers", 0) or 0)
        if not room_name:
            return [(peer_id, self._error("bad_request", "join needs a 'room' name"))]
        if peers < 2:
            return [(peer_id, self._error("bad_request", "join needs 'peers' >= 2"))]
        # Re-join of an already-present member is a no-op (the hub relays
        # the welcome again so a reconnecting process can recover its index).
        if peer_id in self._peer_room:
            idx = self._peer_index[peer_id]
            return [(peer_id, {"type": "welcome", "room": room_name, "index": idx, "peers": peers})]

        room = self._rooms.get(room_name)
        if room is None:
            room = Room(room_name, peers)
            self._rooms[room_name] = room
        if peers != room.size:
            return [(peer_id, self._error("room_mismatch",
                                          f"room {room_name} expects {room.size} peers, got {peers}"))]
        if len(room.members) >= room.size:
            return [(peer_id, self._error("room_full",
                                          f"room {room_name} already has {room.size} members"))]

        index = room.next_index()
        room.members[index] = peer_id
        self._peer_room[peer_id] = room_name
        self._peer_index[peer_id] = index
        logger.info("peer %s joined room %s as index %d (peers=%d)", peer_id, room_name, index, room.size)

        out: List[Tuple[str, Dict]] = []
        out.append((peer_id, {"type": "welcome", "room": room_name, "index": index, "peers": room.size}))
        for m in room.members.values():
            out.append((m, {"type": "peer_joined", "index": index, "peers": room.size}))
        if len(room.members) == room.size and not room._ready_sent:
            room._ready_sent = True
            for m in room.members.values():
                out.append((m, {"type": "room_ready", "peers": room.size}))
        return out

    def _relay(self, peer_id: str, message: Dict, mtype: str) -> List[Tuple[str, Dict]]:
        """Forward one media-plane message to the addressed member."""
        target = int(message.get("to", -1))
        if peer_id not in self._peer_room:
            return [(peer_id, self._error("not_in_room", "not joined"))]
        room_name = self._peer_room[peer_id]
        room = self._rooms.get(room_name)
        if room is None:
            return [(peer_id, self._error("not_in_room", "room gone"))]
        from_index = self._peer_index[peer_id]
        out: List[Tuple[str, Dict]] = []
        if target not in room.members:
            out.append((peer_id, self._error("no_such_member", f"member {target} is not in room {room_name}")))
            return out
        outbound = {"type": mtype, "from": from_index}
        for key in ("sdp", "candidate"):
            if key in message:
                outbound[key] = message[key]
        out.append((room.members[target], outbound))
        return out

    def _on_offer(self, peer_id: str, message: Dict) -> List[Tuple[str, Dict]]:
        return self._relay(peer_id, message, "offer")

    def _on_answer(self, peer_id: str, message: Dict) -> List[Tuple[str, Dict]]:
        return self._relay(peer_id, message, "answer")

    def _on_candidate(self, peer_id: str, message: Dict) -> List[Tuple[str, Dict]]:
        return self._relay(peer_id, message, "candidate")


class SignalingServer:
    """The asyncio WebSocket server around :class:`RoomHub`."""

    def __init__(self, hub: RoomHub) -> None:
        self.hub = hub
        self._connections: Dict[str, wsproto.WebSocketConnection] = {}

    def _next_peer_id(self) -> str:
        # Reuse the hub's monotonically increasing id space so a peer id
        # never collides after a disconnect+rejoin.
        return self.hub._next_peer_id()

    async def handle_connection(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            path = await wsproto.server_handshake(reader, writer)
        except (wsproto.WebSocketError, ConnectionResetError, OSError) as exc:
            logger.warning("handshake failed: %s", exc)
            writer.close()
            return

        peer_id = self._next_peer_id()
        conn = wsproto.WebSocketConnection(reader, writer, is_client=False)
        self._connections[peer_id] = conn
        logger.info("peer %s connected (path=%s)", peer_id, path)

        try:
            while True:
                raw = await conn.recv_text()
                try:
                    message = json.loads(raw)
                except json.JSONDecodeError:
                    await self._send(peer_id, {"type": "error", "code": "bad_json", "message": "the payload is not valid JSON"})
                    continue
                if not isinstance(message, dict):
                    await self._send(peer_id, {"type": "error", "code": "bad_request", "message": "the payload must be a JSON object"})
                    continue
                logger.info("peer %s >> %s", peer_id, message.get("type", "?"))
                for target, outbound in self.hub.handle(peer_id, message):
                    await self._send(target, outbound)
        except wsproto.ConnectionClosed:
            logger.info("peer %s disconnected", peer_id)
        except (ConnectionResetError, OSError) as exc:
            logger.info("peer %s connection error: %s", peer_id, exc)
        finally:
            self._connections.pop(peer_id, None)
            for target, outbound in self.hub.disconnect(peer_id):
                await self._send(target, outbound)
            try:
                writer.close()
            except OSError:
                pass

    async def _send(self, peer_id: str, message: Dict) -> None:
        conn = self._connections.get(peer_id)
        if conn is None:
            return
        try:
            await conn.send_text(json.dumps(message))
        except (wsproto.WebSocketError, OSError) as exc:
            logger.warning("send to peer %s failed: %s", peer_id, exc)


async def main() -> int:
    parser = argparse.ArgumentParser(description="NimRTC conference sample room-hub signalling glue")
    parser.add_argument("--hub", action="store_true", help="run as the WebSocket room hub")
    parser.add_argument("--host", default="127.0.0.1", help="bind address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=9876, help="bind port (default: 9876)")
    args = parser.parse_args()

    if not args.hub:
        parser.error("the glue runs as --hub; the C++ sample connects to it over WebSocket")

    hub = RoomHub()
    server = SignalingServer(hub)

    async def on_client(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        await server.handle_connection(reader, writer)

    listener = await asyncio.start_server(on_client, args.host, args.port)
    logger.info("conference room hub listening on ws://%s:%d", args.host, args.port)
    async with listener:
        await listener.serve_forever()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(asyncio.run(main()))
    except KeyboardInterrupt:
        logger.info("hub stopped")
        sys.exit(0)
