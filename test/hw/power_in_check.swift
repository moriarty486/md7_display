// power_in_check.swift — checks Board A's USB MIDI on Power In.
//
// macOS only. Power the MD-7 on, or send "umd1" on Board A's console, then:
//   swiftc -O power_in_check.swift -o /tmp/power_in_check
//   power_in_check inquiry [count]     Device Inquiry, default 100 times
//   power_in_check ping [seconds]      reply times: Board A alone, and Board C
//                                      through the relay, default 40
//   power_in_check state [channel]     ask for the Free Play sound (CC119) and
//                                      list the messages that come back
import CoreMIDI
import Foundation

setvbuf(stdout, nil, _IOLBF, 0)
let portName = "Power In"

/// Milliseconds on the clock CoreMIDI stamps packets with. Replies are timed by
/// their stamp: a busy Mac can wake this program 100 ms after they arrived.
let timebase: Double = {
    var t = mach_timebase_info_data_t()
    mach_timebase_info(&t)
    return Double(t.numer) / Double(t.denom) / 1e6
}()
func clockMs(_ t: UInt64) -> Double { Double(t) * timebase }

final class Link {
    private var client = MIDIClientRef(), input = MIDIPortRef(), output = MIDIPortRef()
    private var dest = MIDIEndpointRef()
    private let lock = NSCondition()
    private var partial: [UInt8] = [], replies: [([UInt8], Double)] = []
    private var short: [UInt8] = [], channel: [[UInt8]] = []

    init?() {
        func name(_ e: MIDIEndpointRef) -> String {
            var s: Unmanaged<CFString>?
            MIDIObjectGetStringProperty(e, kMIDIPropertyDisplayName, &s)
            return (s?.takeRetainedValue() as String?) ?? ""
        }
        let dests = (0..<MIDIGetNumberOfDestinations()).map { MIDIGetDestination($0) }
        let sources = (0..<MIDIGetNumberOfSources()).map { MIDIGetSource($0) }
        guard let d = dests.first(where: { name($0).contains(portName) }),
              let s = sources.first(where: { name($0).contains(portName) }) else {
            print("No \"\(portName)\" port. Ports: \(dests.map(name))")
            return nil
        }
        dest = d
        MIDIClientCreateWithBlock("power_in_check" as CFString, &client, nil)
        MIDIOutputPortCreate(client, "out" as CFString, &output)
        MIDIInputPortCreateWithBlock(client, "in" as CFString, &input) { [weak self] list, _ in
            self?.receive(list)
        }
        MIDIPortConnectSource(input, s, nil)
    }

    private func receive(_ list: UnsafePointer<MIDIPacketList>) {
        lock.lock()
        defer { lock.signal(); lock.unlock() }
        for packet in list.unsafeSequence() {
            for b in packet.midiData() where b < 0xF8 {
                if b == 0xF0 { partial = [b]; short = []; continue }
                if partial.isEmpty {
                    if b >= 0x80 { short = [b] } else if !short.isEmpty { short.append(b) }
                    if let f = short.first, short.count == (f & 0xE0 == 0xC0 ? 2 : 3) {
                        channel.append(short)
                        short = [f]
                    }
                    continue
                }
                partial.append(b)
                if b == 0xF7 { replies.append((partial, clockMs(packet.pointee.timeStamp))) }
                if b >= 0x80 { partial = [] }
            }
        }
    }

    /// Sends one message and returns the channel messages of the next second.
    func collect(_ bytes: [UInt8]) -> [[UInt8]] {
        lock.lock(); channel = []; lock.unlock()
        var list = MIDIPacketList()
        let p = MIDIPacketListInit(&list)
        _ = MIDIPacketListAdd(&list, MemoryLayout<MIDIPacketList>.size, p, 0, bytes.count, bytes)
        MIDISend(output, dest, &list)
        Thread.sleep(forTimeInterval: 1)
        lock.lock(); defer { lock.unlock() }
        return channel
    }

    /// Sends one message and returns the first reply, with its time in ms.
    func ask(_ bytes: [UInt8], timeout: TimeInterval = 1) -> ([UInt8], Double)? {
        lock.lock(); replies = []; partial = []; lock.unlock()
        var list = MIDIPacketList()
        let p = MIDIPacketListInit(&list)
        _ = MIDIPacketListAdd(&list, MemoryLayout<MIDIPacketList>.size, p, 0, bytes.count, bytes)
        let start = Date(), sent = clockMs(mach_absolute_time())
        MIDISend(output, dest, &list)
        lock.lock(); defer { lock.unlock() }
        while replies.isEmpty {
            if !lock.wait(until: start.addingTimeInterval(timeout)) { return nil }
        }
        return (replies[0].0, replies[0].1 - sent)
    }
}

extension UnsafePointer where Pointee == MIDIPacket {
    func midiData() -> [UInt8] {
        let offset = MemoryLayout<MIDIPacket>.offset(of: \MIDIPacket.data)!
        let raw = UnsafeRawPointer(self).advanced(by: offset)
        return Array(UnsafeRawBufferPointer(start: raw, count: Int(pointee.length)))
    }
}

func inquiry(_ link: Link, _ count: Int) -> Bool {
    var times: [Double] = [], wrong = 0
    for _ in 0..<count {
        guard let (r, ms) = link.ask([0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7]) else { continue }
        if r.count == 15 && Array(r[5...8]) == [0x7D, 0x4D, 0x37, 0x02] { times.append(ms) } else { wrong += 1 }
    }
    times.sort()
    print("\(times.count) of \(count) answered, \(wrong) wrong")
    if let worst = times.last {
        print(String(format: "median %.1f ms, worst %.1f ms", times[times.count / 2], worst))
    }
    return times.count == count
}

/// Takes turns asking Board A (Device Inquiry) and Board C (PING), so both see
/// the same load, and lists the slow ones with when they happened.
func ping(_ link: Link, _ seconds: Double) -> Bool {
    let begin = Date(), names = ["Board A", "Board C"]
    var times: [[Double]] = [[], []], slow: [[String]] = [[], []], lost = [0, 0]
    var seq: UInt8 = 0
    while Date().timeIntervalSince(begin) < seconds {
        seq = seq % 127 + 1
        let asks: [[UInt8]] = [[0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7],
                               [0xF0, 0x7D, 0x4D, 0x37, 0x01, seq, 0x02, 0xF7]]
        for (i, message) in asks.enumerated() {
            guard let (r, ms) = link.ask(message) else { lost[i] += 1; continue }
            if i == 1 && !(r.count > 7 && r[5] == seq && r[6] == 0x42) { lost[i] += 1; continue }
            times[i].append(ms)
            if ms > 15 { slow[i].append(String(format: "%.0f@%.2fs", ms, Date().timeIntervalSince(begin))) }
        }
    }
    for i in 0..<2 {
        let t = times[i].sorted()
        guard let worst = t.last else { print("\(names[i]): no answers"); return false }
        print(String(format: "%@: %d answers, %d lost, median %.1f ms, 99th %.1f, worst %.1f, over 30 ms: %d",
                     names[i], t.count, lost[i], t[t.count / 2], t[t.count * 99 / 100], worst,
                     t.filter { $0 > 30 }.count))
        print("  slow: \(slow[i].prefix(24).joined(separator: " "))")
    }
    return lost == [0, 0] && times[1].max()! < 30
}

func state(_ link: Link, _ channel: Int) -> Bool {
    let got = link.collect([0xB0 | UInt8(channel - 1), 119, 0])
    print("\(got.count) messages: " + got.map { $0.map { String(format: "%02X", $0) }.joined(separator: " ") }
        .joined(separator: ", "))
    return got.contains { $0[0] & 0xF0 == 0xC0 } && got.count > 10
}

let args = CommandLine.arguments
guard args.count > 1, let link = Link() else {
    if args.count < 2 { print("usage: power_in_check inquiry [count] | ping [seconds] | state [channel]") }
    exit(1)
}
let ok: Bool
switch args[1] {
case "inquiry": ok = inquiry(link, args.count > 2 ? Int(args[2]) ?? 100 : 100)
case "ping": ok = ping(link, args.count > 2 ? Double(args[2]) ?? 40 : 40)
case "state": ok = state(link, args.count > 2 ? min(16, max(1, Int(args[2]) ?? 1)) : 1)
default: print("unknown command \(args[1])"); ok = false
}
print(ok ? "PASS" : "FAIL")
exit(ok ? 0 : 1)
