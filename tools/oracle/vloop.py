"""Virtual-time asyncio event loop and deterministic wall clock for the master oracle.

The loop is a bare `asyncio.BaseEventLoop`: no selector, no self-pipe, no socket, no thread.
Time only moves when the loop has nothing ready to run, and then it jumps straight to the
next timer. Nothing here sleeps.

The wall clock is derived from the loop clock, so pyvisonic's two time bases (loop.time()
and datetime.now()) can never drift apart.
"""

from __future__ import annotations

import asyncio
import datetime as _dt
import fractions
import heapq
import os
from asyncio import base_events, events
from typing import Any

# Virtual time is held as an exact integer count of nanoseconds. loop.time() returns float
# seconds because asyncio wants that, but the transcript uses the integer.
NS = 1_000_000_000

# The virtual wall clock starts here (UTC). Any fixed instant will do. It is well away from a
# year or day boundary so that a session never crosses one by accident.
EPOCH = _dt.datetime(2026, 3, 14, 9, 26, 53, tzinfo=_dt.UTC)


# See `VirtualTimeLoop.time`. On by default. ORACLE_EXACT_TIME=0 gives plain floats, which
# sensitivity.py uses to show the difference.
EXACT_TIME = os.environ.get("ORACLE_EXACT_TIME", "1") != "0"


# Diagnostic only, used by sensitivity.py: ORACLE_TIE=lifo runs timers that are due at the
# same nanosecond in the opposite order (last armed first). It shows how much of a transcript
# hangs on the tie rule.
TIE_LAST_ARMED_FIRST = os.environ.get("ORACLE_TIE") == "lifo"


class _ExactSeconds(fractions.Fraction):
    """Loop time as an exact fraction of a second."""

    __slots__ = ()


class LoopStalled(RuntimeError):
    """The loop has no ready callback and no timer: virtual time cannot advance."""


class _NsTimerHandle(events.TimerHandle):
    """A timer with an exact integer deadline and a defined order among equals.

    asyncio orders timers by a float deadline and leaves ties to the shape of the heap.
    Here the order is (deadline in ns, order of creation): of two timers due at the same
    nanosecond, the one armed first runs first. A second implementation can copy that rule.
    """

    __slots__ = ("_when_ns", "_seq")

    def __init__(self, when_ns: int, seq: int, callback: Any, args: Any, loop: Any, context: Any) -> None:
        super().__init__(when_ns / NS, callback, args, loop, context)
        self._when_ns = when_ns
        self._seq = seq

    def _key(self) -> tuple[int, int]:
        return (self._when_ns, -self._seq if TIE_LAST_ARMED_FIRST else self._seq)

    def __hash__(self) -> int:
        return hash(self._key())

    def __lt__(self, other: Any) -> bool:
        return self._key() < other._key()  # noqa: SLF001

    def __le__(self, other: Any) -> bool:
        return self._key() <= other._key()  # noqa: SLF001

    def __gt__(self, other: Any) -> bool:
        return self._key() > other._key()  # noqa: SLF001

    def __ge__(self, other: Any) -> bool:
        return self._key() >= other._key()  # noqa: SLF001

    def __eq__(self, other: object) -> bool:
        return self is other


class LoopLivelock(RuntimeError):
    """Callbacks keep running but virtual time has stopped moving."""


class _VirtualSelector:
    """Stands in for the selector. `select(timeout)` advances virtual time, never blocks."""

    # More loop turns than this at one virtual instant means something is spinning.
    MAX_TURNS_PER_INSTANT = 200_000

    def __init__(self, loop: VirtualTimeLoop) -> None:
        self._loop = loop
        self._turns_at_instant = 0

    def select(self, timeout: float | None = None) -> list[Any]:
        loop = self._loop
        if timeout is None:
            # Nothing ready and nothing scheduled. A real loop would block for ever.
            raise LoopStalled("virtual loop idle with no timers: the session deadlocked")
        self._turns_at_instant += 1
        if timeout > 0:
            # Nothing is ready, so jump to the next timer. BaseEventLoop has already dropped
            # cancelled timers from the head of the heap. Every timer carries its exact
            # deadline in whole nanoseconds (see VirtualTimeLoop.call_at), so no float is
            # read back here.
            when_ns = loop._scheduled[0]._when_ns  # noqa: SLF001
            if when_ns > loop._now_ns:  # noqa: SLF001
                # Everything due at this instant has run. Whoever wants to see how things
                # stand at the end of an instant looks now, before the clock moves.
                if loop.before_advance is not None:
                    loop.before_advance()
                loop._now_ns = when_ns  # noqa: SLF001
                loop.idle_advances += 1
                self._turns_at_instant = 0
        if self._turns_at_instant > self.MAX_TURNS_PER_INSTANT:
            raise LoopLivelock(
                f"{self._turns_at_instant} loop turns at virtual t={loop._now_ns} ns without time moving"  # noqa: SLF001
            )
        return []

    def close(self) -> None:
        return None


class VirtualTimeLoop(base_events.BaseEventLoop):
    """asyncio loop whose clock is virtual. No I/O of any kind is possible on it.

    Time is an integer count of nanoseconds. asyncio wants float seconds, so `time()`
    returns `ns / 1e9`, but every timer deadline is computed and stored in whole
    nanoseconds. A delay is rounded to the nearest nanosecond once, when the timer is
    made. Nothing accumulates float error, and `sleep(1.5)` three times lands on exactly
    4 500 000 000 ns.
    """

    def __init__(self) -> None:
        super().__init__()
        self._now_ns: int = 0
        self.before_advance: Any = None      # called with no arguments just before virtual time moves on
        self.idle_advances: int = 0
        self.sub_ns_sleeps: int = 0
        self._timer_seq: int = 0
        self._selector = _VirtualSelector(self)
        # BaseEventLoop adds this slack when it collects due timers. Half a nanosecond keeps
        # a timer due "now" in and a timer 1 ns ahead out.
        self._clock_resolution = 0.5e-9

    # -- clock ---------------------------------------------------------------------------
    def time(self) -> float:
        if EXACT_TIME:
            # An exact rational that behaves as a number. pyvisonic subtracts two loop times
            # and compares the result with a whole number of seconds
            # (py_visonic_sequencer.py:1012). On virtual time the two are often exactly N
            # seconds apart, and with floats the comparison then goes whichever way the
            # rounding falls. An exact difference gives the answer integer arithmetic gives.
            return _ExactSeconds(self._now_ns, NS)  # type: ignore[return-value]
        return self._now_ns / NS

    def time_ns(self) -> int:
        return self._now_ns

    # -- timers --------------------------------------------------------------------------
    def call_later(self, delay: float, callback: Any, *args: Any, context: Any = None) -> asyncio.TimerHandle:
        if delay <= 0:
            delay_ns = 0
        else:
            delay_ns = round(delay * NS)
            if delay_ns < 1:
                # A positive sleep shorter than 1 ns. pyvisonic asks for these:
                # `sleep(min(remaining, 0.01))` at py_visonic_despatcher.py:327, where
                # `remaining` is a difference of two floats and can come out as 1e-16.
                # On a real clock time moves on anyway. Here it must be made to move, or the
                # caller spins for ever at one instant.
                delay_ns = 1
                self.sub_ns_sleeps += 1
        return self._call_at_ns(self._now_ns + delay_ns, callback, *args, context=context)

    def call_at(self, when: float, callback: Any, *args: Any, context: Any = None) -> asyncio.TimerHandle:
        return self._call_at_ns(round(when * NS), callback, *args, context=context)

    def call_at_ns(self, when_ns: int, callback: Any, *args: Any) -> asyncio.TimerHandle:
        """Exact entry point for the harness's own timers."""
        return self._call_at_ns(when_ns, callback, *args, context=None)

    def _call_at_ns(self, when_ns: int, callback: Any, *args: Any, context: Any) -> asyncio.TimerHandle:
        # The body of BaseEventLoop.call_at, with a handle that knows its exact deadline.
        self._check_closed()
        self._timer_seq += 1
        timer = _NsTimerHandle(when_ns, self._timer_seq, callback, args, self, context)
        heapq.heappush(self._scheduled, timer)
        timer._scheduled = True  # noqa: SLF001
        return timer

    # -- the three hooks BaseEventLoop leaves to subclasses -----------------------------
    def _process_events(self, event_list: list[Any]) -> None:
        return None

    def _write_to_self(self) -> None:
        # Called by call_soon_threadsafe. There is no other thread and no selector to wake.
        return None

    # -- refuse every route to real I/O -------------------------------------------------
    def _refuse(self, *args: Any, **kwargs: Any) -> Any:
        raise RuntimeError("VirtualTimeLoop: real I/O is not allowed in the master oracle")

    create_connection = _refuse  # type: ignore[assignment]
    create_server = _refuse  # type: ignore[assignment]
    create_datagram_endpoint = _refuse  # type: ignore[assignment]
    create_unix_connection = _refuse  # type: ignore[assignment]
    create_unix_server = _refuse  # type: ignore[assignment]
    connect_read_pipe = _refuse  # type: ignore[assignment]
    connect_write_pipe = _refuse  # type: ignore[assignment]
    subprocess_exec = _refuse  # type: ignore[assignment]
    subprocess_shell = _refuse  # type: ignore[assignment]
    run_in_executor = _refuse  # type: ignore[assignment]
    getaddrinfo = _refuse  # type: ignore[assignment]
    getnameinfo = _refuse  # type: ignore[assignment]
    sock_connect = _refuse  # type: ignore[assignment]
    sock_recv = _refuse  # type: ignore[assignment]
    sock_sendall = _refuse  # type: ignore[assignment]
    add_reader = _refuse  # type: ignore[assignment]
    add_writer = _refuse  # type: ignore[assignment]


class VirtualWallClock:
    """Wall clock = EPOCH + loop time, to the microsecond. A pure function of the loop clock.

    Reading it never changes it. Two reads in the same loop turn return the same instant,
    which is what lets a second implementation reproduce every time comparison exactly.
    """

    def __init__(self, loop: VirtualTimeLoop) -> None:
        self._loop = loop
        self.reads: int = 0
        self._last_order_us: int = -1
        self.order_stamps: int = 0
        self.max_order_lead_us: int = 0

    def now_us(self) -> int:
        self.reads += 1
        return self._loop.time_ns() // 1000

    def now(self, tz: _dt.tzinfo | None = None) -> _dt.datetime:
        stamp = EPOCH + _dt.timedelta(microseconds=self.now_us())
        if tz is None:
            return stamp.replace(tzinfo=None)  # naive UTC: the harness pins TZ=UTC
        return stamp.astimezone(tz)

    def order_stamp(self) -> _dt.datetime:
        """A strictly increasing stamp, for send-queue ordering only.

        pyvisonic orders its send queue by `VisonicListEntry.created`, a wall-clock stamp
        (py_types_sending.py:251 and 261-265). On a real machine two reads never return the
        same microsecond, so entries of equal priority leave in the order they were made.
        With a clock that stands still inside a loop turn they would tie, and the heap would
        pop them in an order that real time never produces. This stamp restores first in,
        first out, and it is the only place where the harness lets "time" depend on the
        number of reads. It is never used for an interval.
        """
        us = self._loop.time_ns() // 1000
        if us <= self._last_order_us:
            us = self._last_order_us + 1
        self.max_order_lead_us = max(self.max_order_lead_us, us - self._loop.time_ns() // 1000)
        self._last_order_us = us
        self.order_stamps += 1
        return (EPOCH + _dt.timedelta(microseconds=us)).astimezone()


def make_datetime_class(clock: VirtualWallClock) -> type[_dt.datetime]:
    """A `datetime` subclass whose now()/utcnow()/today() read the virtual wall clock.

    Everything else (construction, arithmetic, fromtimestamp, astimezone) is the real thing.
    """

    class VirtualDatetime(_dt.datetime):
        @classmethod
        def now(cls, tz: _dt.tzinfo | None = None) -> _dt.datetime:  # type: ignore[override]
            real = clock.now(tz)
            return cls(
                real.year, real.month, real.day, real.hour, real.minute, real.second,
                real.microsecond, tzinfo=real.tzinfo,
            )

        @classmethod
        def utcnow(cls) -> _dt.datetime:  # type: ignore[override]
            return cls.now(_dt.UTC).replace(tzinfo=None)

        @classmethod
        def today(cls) -> _dt.datetime:  # type: ignore[override]
            return cls.now()

    VirtualDatetime.__name__ = "datetime"
    VirtualDatetime.__qualname__ = "datetime"
    return VirtualDatetime


def new_loop() -> VirtualTimeLoop:
    loop = VirtualTimeLoop()
    asyncio.set_event_loop(loop)
    return loop
