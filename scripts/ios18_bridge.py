"""iOS 18.7.7 Touch & Tunnel Bridge for pcm_ios.

Default mode (CoreDevice 0x101 Multi-Touch HID on 127.0.0.1:8102):
  1. Ensures Personalized DeveloperDiskImage is mounted (mounter auto-mount --userspace).
  2. Opens a pure-Python UserspaceRsdTunnel + UniversalHIDServiceService (mainTouchscreen 0x101).
  3. Serves the binary 16-byte PCMTouchPacket / 24-byte PCMTouchAck protocol on 127.0.0.1:8102,
     translating PC WASD, F1 continuous camera, Fire drag, Taps, Swipes, and Direct mouse
     into up to 5 simultaneous persistent hardware-digitizer contacts (~0.03-0.5ms per report).

Legacy options:
  --wda          Run WebDriverAgentRunner over userspace tunnel (port 8100 / 8101 fallback).
  --tunnel-only  Run external pymobiledevice3 remote tunneld (requires Admin).
"""
import argparse
import asyncio
import json
import math
import socket
import struct
import subprocess
import sys
import time
from typing import Optional

TOUCH_MAGIC = 0x544D4350  # 'PCMT' little-endian
ACK_MAGIC = 0x4B434150    # 'PACK' little-endian
TOUCH_PKT_STRUCT = struct.Struct("<IBBHff")
ACK_PKT_STRUCT = struct.Struct("<IBBHffff")

ACTION_DOWN = 0
ACTION_MOVE = 1
ACTION_UP = 2
ACTION_RELEASE_ALL = 3

PORTRAIT_WIDTH_PT = 375.0
PORTRAIT_HEIGHT_PT = 812.0


def detect_wda_bundle_id() -> str:
    try:
        out = subprocess.check_output(
            [sys.executable, "-m", "pymobiledevice3", "apps", "list"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=10,
        )
        apps = json.loads(out)
        for bundle_id in apps.keys():
            if "WebDriverAgentRunner" in bundle_id:
                return bundle_id
    except Exception:
        pass
    return "com.facebook.WebDriverAgentRunner.xctrunner"


def display_norm_to_portrait_u16(
    ux: float, uy: float, orient: int
) -> tuple[int, int, float, float, float, float]:
    """Map display normalized coordinates (matching PC shader rotation) to UInt16 Portrait (0..65535)."""
    if not (math.isfinite(ux) and math.isfinite(uy)):
        ux, uy = 0.5, 0.5
    ux = min(0.998, max(0.002, ux))
    uy = min(0.998, max(0.002, uy))

    ori = orient & 0x3
    if ori == 1:  # LandscapeRight
        px_norm = 1.0 - uy
        py_norm = ux
    elif ori == 2:  # PortraitUpsideDown
        px_norm = 1.0 - ux
        py_norm = 1.0 - uy
    elif ori == 3:  # LandscapeLeft
        px_norm = uy
        py_norm = 1.0 - ux
    else:  # Portrait
        px_norm = ux
        py_norm = uy

    hx = max(0, min(65535, round(px_norm * 65535.0)))
    hy = max(0, min(65535, round(py_norm * 65535.0)))
    if ori in (1, 3):
        sw, sh = PORTRAIT_HEIGHT_PT, PORTRAIT_WIDTH_PT
    else:
        sw, sh = PORTRAIT_WIDTH_PT, PORTRAIT_HEIGHT_PT
    return hx, hy, ux * sw, uy * sh, sw, sh


def compact_touch_batch(
    packets: list[tuple[int, int, int, float, float]],
) -> list[tuple[int, int, int, float, float]]:
    """Collapse per-finger Move packets (even when interleaved across fingers) while preserving all Down/Up/ReleaseAll edges."""
    compact: list[tuple[int, int, int, float, float]] = []
    for pkt in packets:
        fid, act, _, _, _ = pkt
        if act == ACTION_MOVE:
            replaced = False
            for idx in range(len(compact) - 1, -1, -1):
                prev_fid, prev_act, _, _, _ = compact[idx]
                if prev_act == ACTION_RELEASE_ALL:
                    break
                if prev_fid == fid:
                    if prev_act == ACTION_MOVE:
                        compact[idx] = pkt
                        replaced = True
                    break
            if replaced:
                continue
        compact.append(pkt)
    return compact


class HidTouchSession:
    """Thread-safe / single-loop owner of UserspaceRsdTunnel + UniversalHIDServiceService (0x101)."""

    def __init__(self, serial: Optional[str] = None, verbose: bool = False) -> None:
        self.serial = serial or None
        self.verbose = verbose
        self._lock = asyncio.Lock()
        self._tunnel = None
        self._rsd = None
        self._hid = None
        # pc_finger_id -> (hid_identity, hid_x, hid_y, down_ts_ns)
        self._contacts: dict[int, tuple[int, int, int, int]] = {}
        # Tracks desired active contacts (ori, ux, uy) cleanly across USB/CoreDevice reconnects.
        self._desired_contacts: dict[int, tuple[int, float, float]] = {}
        self._last_up_ns: dict[int, int] = {}
        self._last_any_up_ns: int = 0
        self._ts_origin_ns: int = time.perf_counter_ns()
        self._ts_bias_ns: int = 1_000_000_000
        self._last_hid_ts: int = 0
        self._packets_forwarded = 0
        self._last_ack_send_mono: float = 0.0
        self._last_ack_orient: int = -1
        self._reconnect_not_before: float = 0.0
        self._reconnect_failures: int = 0
        self._last_disconnect_log: float = 0.0

    def _next_hid_timestamp(self, min_delta_ns: int = 100_000) -> int:
        # Windows time.monotonic_ns() steps in 15.6ms jumps; QPC perf_counter_ns() has 100ns resolution.
        elapsed = max(0, time.perf_counter_ns() - self._ts_origin_ns)
        cand = elapsed + self._ts_bias_ns
        if cand < self._last_hid_ts + min_delta_ns:
            self._ts_bias_ns += (self._last_hid_ts + min_delta_ns) - cand
            cand = self._last_hid_ts + min_delta_ns
        self._last_hid_ts = cand
        return cand & ((1 << 48) - 1)

    async def ensure_connected(self) -> bool:
        if self._hid is not None:
            return True
        now = time.monotonic()
        if now < self._reconnect_not_before:
            return False
        async with self._lock:
            if self._hid is not None:
                return True
            now = time.monotonic()
            if now < self._reconnect_not_before:
                return False
            from pymobiledevice3.remote.core_device.hid_service import (
                DIGITIZER_SURFACE_MAIN_TOUCHSCREEN,
                UniversalHIDServiceService,
            )
            from pymobiledevice3.remote.userspace_tunnel import UserspaceRsdTunnel

            await self._close_unlocked()
            try:
                tunnel = UserspaceRsdTunnel(serial=self.serial)
                rsd = await tunnel.aopen()
                hid = UniversalHIDServiceService(rsd)
                await hid.__aenter__()
                # Empty warmup report attaches mainTouchscreen (0x101) cleanly before first touch.
                await hid.send_multitouch(
                    [], service_id=DIGITIZER_SURFACE_MAIN_TOUCHSCREEN, timestamp=self._next_hid_timestamp()
                )
            except Exception as exc:
                self._reconnect_failures += 1
                backoff = min(2.0, 0.5 * self._reconnect_failures)
                self._reconnect_not_before = time.monotonic() + backoff
                if (time.monotonic() - self._last_disconnect_log) >= 1.5:
                    self._last_disconnect_log = time.monotonic()
                    print(f"[HID] CoreDevice unavailable ({exc}); retrying in {backoff:.1f}s...")
                await self._close_unlocked()
                return False

            self._tunnel = tunnel
            self._rsd = rsd
            self._hid = hid
            self._contacts.clear()
            self._reconnect_failures = 0
            self._reconnect_not_before = 0.0
            print(f"[HID] CoreDevice 0x101 connected (UDID: {rsd.udid})")

            # Restore any still-held fingers (e.g. WASD or Fire) smoothly after a transient USB blip.
            if self._desired_contacts:
                restore_list = sorted(self._desired_contacts.items(), key=lambda kv: kv[0])
                cur_ts = max(0, time.perf_counter_ns() - self._ts_origin_ns) + self._ts_bias_ns
                for fid, (ori, ux, uy) in restore_list:
                    if fid >= 10:
                        continue
                    hx, hy, _, _, _, _ = display_norm_to_portrait_u16(ux, uy, ori)
                    hid_id = self._allocate_identity(fid)
                    self._contacts[fid] = (hid_id, hx, hy, cur_ts)
                if self._contacts:
                    down_ts = await self._emit_report_unlocked(min_delta_ns=2_000_000)
                    for fid, entry in list(self._contacts.items()):
                        self._contacts[fid] = (entry[0], entry[1], entry[2], down_ts)
            return True

    async def _close_unlocked(self) -> None:
        self._contacts.clear()
        hid, self._hid = self._hid, None
        tunnel, self._tunnel = self._tunnel, None
        self._rsd = None
        if hid is not None:
            try:
                await hid.__aexit__(None, None, None)
            except Exception:
                pass
        if tunnel is not None:
            try:
                await asyncio.wait_for(tunnel.aclose(), timeout=3.0)
            except Exception:
                pass

    async def close(self) -> None:
        async with self._lock:
            if self._hid is not None and self._contacts:
                try:
                    await self._send_release_all_unlocked()
                except Exception:
                    pass
            await self._close_unlocked()

    def _allocate_identity(self, pc_finger_id: int) -> int:
        if pc_finger_id in self._contacts:
            return self._contacts[pc_finger_id][0]
        used = {entry[0] for entry in self._contacts.values()}

        # Hard Slot Reservation (0=WASD, 1=Look/LookAlt, 2=Fire, 3..4=Tap/Swipe/Zoom).
        # Core movement/aim/shoot slots 0, 1, 2 can NEVER be stolen or evicted by Tap keys!
        if pc_finger_id == 0:
            if 0 in used:
                self._pop_contact_by_hid_id(0)
            return 0
        if pc_finger_id == 1:
            if 1 in used:
                self._pop_contact_by_hid_id(1)
            return 1
        if pc_finger_id == 2:
            if 2 in used:
                self._pop_contact_by_hid_id(2)
            return 2
        if pc_finger_id == 9:
            # LookAlt/Direct isolates on Ping-Pong slot 4 when free so Up(1)->Down(9) never reuses the same HID ID.
            if 4 not in used and not any(entry[0] == 4 for k, entry in self._contacts.items() if 3 <= k <= 8):
                return 4
            if 1 not in used:
                return 1
            for cand in (3, 4):
                if cand not in used:
                    return cand

        # pc_finger_id in 3..8 (Tap / Swipe / Zoom): strictly confined to hardware slots {3, 4}.
        for cand in (3, 4):
            if cand not in used:
                return cand

        victim = self._pick_oldest_tap_victim()
        if victim is not None:
            victim_pc, victim_id, _, _ = victim
            self._contacts.pop(victim_pc, None)
            return victim_id
        # Should not happen unless an invariant broke elsewhere; preserve 0,1,2 by recycling slot 4.
        self._pop_contact_by_hid_id(4)
        return 4

    def _pop_contact_by_hid_id(self, target_hid_id: int) -> Optional[tuple[int, int, int, int]]:
        for pc_k, entry in list(self._contacts.items()):
            if entry[0] == target_hid_id:
                self._contacts.pop(pc_k, None)
                return (pc_k, entry[0], entry[1], entry[2])
        return None

    def _pick_oldest_tap_victim(self) -> Optional[tuple[int, int, int, int]]:
        candidates = [
            (entry[3], pc_k, entry[0], entry[1], entry[2])
            for pc_k, entry in self._contacts.items()
            if entry[0] in (3, 4) and pc_k not in (0, 1, 2)
        ]
        if not candidates:
            return None
        _, pc_k, hid_id, hx, hy = min(candidates, key=lambda item: item[0])
        return (pc_k, hid_id, hx, hy)

    @staticmethod
    def _hid_types():
        from pymobiledevice3.remote.core_device.hid_service import (
            DIGITIZER_SURFACE_MAIN_TOUCHSCREEN,
            TouchscreenContact,
        )
        return DIGITIZER_SURFACE_MAIN_TOUCHSCREEN, TouchscreenContact

    async def _emit_report_unlocked(
        self,
        released: Optional[tuple[int, int, int]] = None,
        min_delta_ns: int = 100_000,
    ) -> int:
        surface_id, contact_cls = self._hid_types()

        if self._hid is None:
            raise RuntimeError("HID service not connected")

        # Keep contact slot order deterministic (sorted by hid_id) so WASD (0), Look (1), Fire (2) never shuffle.
        frame = [
            contact_cls(hid_id, hx, hy, True)
            for hid_id, hx, hy, _ in sorted(self._contacts.values(), key=lambda e: e[0])
        ]
        if released is not None:
            rel_id, rel_x, rel_y = released
            frame.append(contact_cls(rel_id, rel_x, rel_y, False))
        ts = self._next_hid_timestamp(min_delta_ns=min_delta_ns)
        await self._hid.send_multitouch(frame, service_id=surface_id, timestamp=ts)
        self._packets_forwarded += 1
        return ts

    async def _send_release_all_unlocked(self) -> None:
        surface_id, contact_cls = self._hid_types()

        if self._hid is None or not self._contacts:
            self._contacts.clear()
            return
        frame = [
            contact_cls(hid_id, hx, hy, False)
            for hid_id, hx, hy, _ in self._contacts.values()
        ]
        self._contacts.clear()
        ts = self._next_hid_timestamp(min_delta_ns=2_000_000)
        await self._hid.send_multitouch(frame, service_id=surface_id, timestamp=ts)
        self._packets_forwarded += 1

    async def release_all(self) -> None:
        async with self._lock:
            self._desired_contacts.clear()
            if self._hid is not None and self._contacts:
                try:
                    await self._send_release_all_unlocked()
                except Exception:
                    await self._close_unlocked()

    def _update_desired_contacts(self, compact: list[tuple[int, int, int, float, float]]) -> None:
        for fid, act, ori, ux, uy in compact:
            if act == ACTION_RELEASE_ALL:
                self._desired_contacts.clear()
            elif fid < 10:
                if act in (ACTION_DOWN, ACTION_MOVE):
                    self._desired_contacts[fid] = (ori, ux, uy)
                elif act == ACTION_UP:
                    self._desired_contacts.pop(fid, None)

    async def process_batch(
        self, packets: list[tuple[int, int, int, float, float]]
    ) -> Optional[tuple[int, float, float, float, float, bool]]:
        """Process a batch of decoded TouchPackets; returns info for AckPacket throttling."""
        if not packets:
            return None

        compact = compact_touch_batch(packets)

        self._update_desired_contacts(compact)
        last_ack: Optional[tuple[int, float, float, float, float, bool]] = None

        async with self._lock:
            if self._hid is None:
                return None

            idx = 0
            n_pkt = len(compact)
            while idx < n_pkt:
                fid, act, ori, ux, uy = compact[idx]
                if act == ACTION_RELEASE_ALL:
                    await self._send_release_all_unlocked()
                    idx += 1
                    continue

                if fid >= 10:
                    idx += 1
                    continue

                cur_est_ts = max(0, time.perf_counter_ns() - self._ts_origin_ns) + self._ts_bias_ns

                # Coalesce multiple consecutive Moves for already-active fingers (e.g. Fire + Look) into ONE HID frame.
                if act == ACTION_MOVE and fid in self._contacts:
                    any_changed = False
                    max_gap_ns = 100_000
                    while idx < n_pkt:
                        mfid, mact, mori, mux, muy = compact[idx]
                        if mact != ACTION_MOVE or mfid >= 10 or mfid not in self._contacts:
                            break
                        hx, hy, pt_x, pt_y, sw, sh = display_norm_to_portrait_u16(mux, muy, mori)
                        hid_id, old_x, old_y, down_ts = self._contacts[mfid]
                        if hx != old_x or hy != old_y:
                            if cur_est_ts - down_ts < 2_000_000:
                                max_gap_ns = 2_000_000
                            self._contacts[mfid] = (hid_id, hx, hy, down_ts)
                            any_changed = True
                        last_ack = (mori & 0x3, pt_x, pt_y, sw, sh, False)
                        idx += 1
                    if any_changed:
                        await self._emit_report_unlocked(min_delta_ns=max_gap_ns)
                    continue

                hx, hy, pt_x, pt_y, sw, sh = display_norm_to_portrait_u16(ux, uy, ori)

                if act == ACTION_DOWN:
                    gap_ns = 100_000
                    # If same finger was somehow still active, lift cleanly first so UIKit sees new TouchBegan.
                    if fid in self._contacts:
                        old_id, old_x, old_y, _ = self._contacts.pop(fid)
                        up_ts = await self._emit_report_unlocked(
                            released=(old_id, old_x, old_y), min_delta_ns=2_000_000
                        )
                        self._last_up_ns[fid] = up_ts
                        self._last_any_up_ns = up_ts
                        gap_ns = 2_000_000
                    elif fid in self._last_up_ns and (cur_est_ts - self._last_up_ns[fid]) < 2_000_000:
                        gap_ns = 2_000_000
                    elif self._last_any_up_ns and (cur_est_ts - self._last_any_up_ns) < 2_000_000:
                        # Ensure alternating Ping-Pong slots keep a clean >=2ms HID report timestamp separation.
                        gap_ns = 2_000_000
                    if (3 <= fid <= 8 or (fid == 9 and any(e[0] == 1 for e in self._contacts.values()))):
                        used_tap = {e[0] for e in self._contacts.values() if e[0] in (3, 4)}
                        if 3 in used_tap and 4 in used_tap and fid not in self._contacts:
                            victim = self._pick_oldest_tap_victim()
                            if victim is not None:
                                vpc, vhid, vx, vy = victim
                                self._contacts.pop(vpc, None)
                                up_ts = await self._emit_report_unlocked(
                                    released=(vhid, vx, vy), min_delta_ns=2_000_000
                                )
                                self._last_up_ns[vpc] = up_ts
                                self._last_any_up_ns = up_ts
                                gap_ns = 2_000_000
                    hid_id = self._allocate_identity(fid)
                    self._contacts[fid] = (hid_id, hx, hy, cur_est_ts)
                    down_ts = await self._emit_report_unlocked(min_delta_ns=gap_ns)
                    self._contacts[fid] = (hid_id, hx, hy, down_ts)
                    last_ack = (ori & 0x3, pt_x, pt_y, sw, sh, True)
                    idx += 1

                elif act == ACTION_MOVE:
                    # Fallback Move when fid is not yet in self._contacts (auto-press).
                    gap_ns = 100_000
                    if 3 <= fid <= 8:
                        used_tap = {e[0] for e in self._contacts.values() if e[0] in (3, 4)}
                        if 3 in used_tap and 4 in used_tap:
                            victim = self._pick_oldest_tap_victim()
                            if victim is not None:
                                vpc, vhid, vx, vy = victim
                                self._contacts.pop(vpc, None)
                                up_ts = await self._emit_report_unlocked(
                                    released=(vhid, vx, vy), min_delta_ns=2_000_000
                                )
                                self._last_up_ns[vpc] = up_ts
                                self._last_any_up_ns = up_ts
                                gap_ns = 2_000_000
                    hid_id = self._allocate_identity(fid)
                    self._contacts[fid] = (hid_id, hx, hy, cur_est_ts)
                    down_ts = await self._emit_report_unlocked(min_delta_ns=gap_ns)
                    self._contacts[fid] = (hid_id, hx, hy, down_ts)
                    last_ack = (ori & 0x3, pt_x, pt_y, sw, sh, False)
                    idx += 1

                elif act == ACTION_UP:
                    if fid in self._contacts:
                        hid_id, old_x, old_y, down_ts = self._contacts[fid]
                        gap_ns = 2_000_000 if (cur_est_ts - down_ts < 2_000_000) else 100_000
                        if hx != old_x or hy != old_y:
                            self._contacts[fid] = (hid_id, hx, hy, down_ts)
                            await self._emit_report_unlocked(min_delta_ns=gap_ns)
                            gap_ns = 2_000_000
                        self._contacts.pop(fid, None)
                        up_ts = await self._emit_report_unlocked(
                            released=(hid_id, hx, hy), min_delta_ns=gap_ns
                        )
                        self._last_up_ns[fid] = up_ts
                        self._last_any_up_ns = up_ts
                    last_ack = (ori & 0x3, pt_x, pt_y, sw, sh, True)
                    idx += 1
                else:
                    idx += 1

        return last_ack


async def handle_client(
    reader: asyncio.StreamReader,
    writer: asyncio.StreamWriter,
    session: HidTouchSession,
) -> None:
    sock = writer.get_extra_info("socket")
    if sock is not None:
        try:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError:
            pass

    peer = writer.get_extra_info("peername")
    print(f"[HID] PC client connected: {peer}")
    buf = bytearray()

    try:
        while True:
            chunk = await reader.read(65536)
            if not chunk:
                break
            buf.extend(chunk)

            parsed: list[tuple[int, int, int, float, float]] = []
            off = 0
            pkt_size = TOUCH_PKT_STRUCT.size
            while len(buf) - off >= pkt_size:
                magic, fid, act, reserved, ux, uy = TOUCH_PKT_STRUCT.unpack_from(buf, off)
                if magic != TOUCH_MAGIC:
                    off += 1
                    continue
                off += pkt_size
                parsed.append((fid, act, reserved & 0x3, ux, uy))
            if off > 0:
                del buf[:off]

            if not parsed:
                continue

            ack_info = None
            try:
                if session._hid is None:
                    await session.ensure_connected()
                if session._hid is not None:
                    ack_info = await session.process_batch(parsed)
                else:
                    # Keep latest desired key states while discarding stale queued mouse Moves during USB blip.
                    compact_only = [p for p in parsed]
                    session._update_desired_contacts(compact_only)
            except Exception as exc:
                now = time.monotonic()
                if (now - session._last_disconnect_log) >= 1.5:
                    session._last_disconnect_log = now
                    print(f"[HID] CoreDevice dropped ({exc}); scheduling clean reconnect...")
                await session.close()
                session._reconnect_not_before = now + 0.5
                session._reconnect_failures = 1
                compact_only = [p for p in parsed]
                session._update_desired_contacts(compact_only)
                ack_info = None

            if ack_info is not None:
                ori, pt_x, pt_y, sw, sh, force_ack = ack_info
                now_ack = time.monotonic()
                if force_ack or ori != session._last_ack_orient or (now_ack - session._last_ack_send_mono) >= 0.040:
                    session._last_ack_orient = ori
                    session._last_ack_send_mono = now_ack
                    writer.write(ACK_PKT_STRUCT.pack(ACK_MAGIC, ori, 1, 0, pt_x, pt_y, sw, sh))
                    await writer.drain()
    except (ConnectionResetError, BrokenPipeError, asyncio.CancelledError):
        pass
    finally:
        await session.release_all()
        try:
            writer.close()
            await writer.wait_closed()
        except Exception:
            pass
        print(f"[HID] PC client disconnected: {peer}")


async def run_hid_bridge(host: str, port: int, serial: Optional[str], verbose: bool) -> int:
    winmm_period_set = False
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x00000080)
            if ctypes.windll.winmm.timeBeginPeriod(1) == 0:
                winmm_period_set = True
        except Exception:
            pass

    session = HidTouchSession(serial=serial, verbose=verbose)
    while not await session.ensure_connected():
        print("[HID] Waiting for iPhone USB / CoreDevice tunnel...")
        await asyncio.sleep(0.8)

    server = await asyncio.start_server(
        lambda r, w: handle_client(r, w, session),
        host=host,
        port=port,
    )

    async def _reconnect_watchdog() -> None:
        while True:
            await asyncio.sleep(0.6)
            if session._hid is None:
                await session.ensure_connected()

    watchdog_task = asyncio.create_task(_reconnect_watchdog())
    print(f"[HID] Listening on {host}:{port} -> CoreDevice mainTouchscreen (0x101)")
    print("[HID] Keep this window open and click Connect USB in pcm_ios.exe (Ctrl+C to stop).")
    try:
        async with server:
            await server.serve_forever()
    except asyncio.CancelledError:
        pass
    finally:
        watchdog_task.cancel()
        with contextlib.suppress(BaseException):
            await watchdog_task
        await session.close()
        if winmm_period_set:
            try:
                import ctypes
                ctypes.windll.winmm.timeEndPeriod(1)
            except Exception:
                pass
    return 0


def ensure_ddi_mounted() -> None:
    print("Ensuring Personalized DeveloperDiskImage is mounted (iOS 18)...")
    mount_rc = subprocess.call([
        sys.executable,
        "-m",
        "pymobiledevice3",
        "mounter",
        "auto-mount",
        "--userspace",
    ])
    if mount_rc != 0:
        print("WARNING: mounter auto-mount exited with", mount_rc)


def main() -> int:
    parser = argparse.ArgumentParser(description="iOS 18.7.7 CoreDevice HID / WDA Bridge")
    parser.add_argument(
        "--bundle-id",
        default="",
        help="Installed WebDriverAgentRunner bundle ID (used with --wda)",
    )
    parser.add_argument(
        "--wda",
        action="store_true",
        help="Legacy mode: launch WebDriverAgentRunner over userspace tunnel (port 8100/8101)",
    )
    parser.add_argument(
        "--tunnel-only",
        action="store_true",
        help="Legacy option: run external pymobiledevice3 remote tunneld (requires Admin)",
    )
    parser.add_argument(
        "--host",
        default="127.0.0.1",
        help="Local TCP bind host for CoreDevice HID bridge (default: 127.0.0.1)",
    )
    parser.add_argument(
        "--port",
        type=int,
        default=8102,
        help="Local TCP port for CoreDevice HID bridge (default: 8102)",
    )
    parser.add_argument(
        "--serial",
        default="",
        help="Optional iPhone USB UDID/serial when multiple devices are connected",
    )
    parser.add_argument(
        "--skip-mount",
        action="store_true",
        help="Skip DDI auto-mount check if DeveloperDiskImage is already mounted",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Enable verbose diagnostic output",
    )
    args = parser.parse_args()

    try:
        import pymobiledevice3  # noqa: F401
    except ImportError:
        print("pymobiledevice3 not installed. Run: python -m pip install -U pymobiledevice3")
        return 1

    if args.tunnel_only:
        return subprocess.call([sys.executable, "-m", "pymobiledevice3", "remote", "tunneld"])

    if not args.skip_mount:
        ensure_ddi_mounted()

    if args.wda:
        bundle_id = args.bundle_id.strip() or detect_wda_bundle_id()
        print(f"Detected/Using WDA bundle ID: {bundle_id}")
        print("Starting iOS 18 userspace tunnel + WebDriverAgentRunner (keep this window open)...")
        return subprocess.call([
            sys.executable,
            "-m",
            "pymobiledevice3",
            "developer",
            "dvt",
            "xcuitest",
            "--userspace",
            bundle_id,
        ])

    try:
        if sys.platform == "win32":
            asyncio.set_event_loop_policy(asyncio.WindowsSelectorEventLoopPolicy())
        return asyncio.run(run_hid_bridge(args.host, args.port, args.serial, args.verbose))
    except KeyboardInterrupt:
        print("\n[HID] Bridge stopped.")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
