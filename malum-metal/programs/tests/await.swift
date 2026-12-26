// await: Swift's "await commandBuffer.scheduled()" and "completed()" come back, before and after the commit, and leave the
// command buffer without an error. Each await has a task of its own, so that one that never ends is a failure.
//
// SPDX-License-Identifier: MIT
import Foundation
import Metal

setbuf(stdout, nil)
struct Box: @unchecked Sendable { let buffer: MTLCommandBuffer }
var failed = 0
func check(_ ok: Bool, _ what: String) {
    print((ok ? "ok   " : "FAIL ") + what)
    if !ok { failed += 1 }
}
func waiter(_ b: Box, scheduled: Bool) -> DispatchSemaphore {
    let done = DispatchSemaphore(value: 0)
    Task.detached {
        if scheduled { await b.buffer.scheduled() } else { await b.buffer.completed() }
        done.signal()
    }
    return done
}
guard let device = MTLCreateSystemDefaultDevice(), let queue = device.makeCommandQueue(),
      let memory = device.makeBuffer(length: 65536) else { print("FAIL no device"); exit(1) }
for scheduled in [true, false] {
    let name = scheduled ? "scheduled()" : "completed()"
    for early in [true, false] {
        let b = Box(buffer: queue.makeCommandBuffer()!)
        let blit = b.buffer.makeBlitCommandEncoder()!
        blit.fill(buffer: memory, range: 0..<65536, value: 7)
        blit.endEncoding()
        var done: DispatchSemaphore?
        if early {
            done = waiter(b, scheduled: scheduled)
            usleep(50_000)
        }
        b.buffer.commit()
        if !early {
            b.buffer.waitUntilCompleted()
            done = waiter(b, scheduled: scheduled)
        }
        check(done!.wait(timeout: .now() + 3) == .success, "\(name) \(early ? "before the commit" : "after the end") comes back")
        b.buffer.waitUntilCompleted()
        check(b.buffer.status == .completed && b.buffer.error == nil, "  and the command buffer has no error (\(b.buffer.status.rawValue))")
    }
}
do {  // after every handler, also one that was added after the await began
    final class Log: @unchecked Sendable {
        let lock = NSLock()
        var words: [String] = []
        func add(_ word: String) { lock.withLock { words.append(word) } }
    }
    let b = Box(buffer: queue.makeCommandBuffer()!), log = Log(), done = DispatchSemaphore(value: 0)
    b.buffer.addScheduledHandler { _ in log.add("scheduled") }
    b.buffer.addCompletedHandler { _ in
        usleep(50_000)
        log.add("first")
    }
    Task.detached {
        await b.buffer.completed()
        log.add("await")
        done.signal()
    }
    usleep(50_000)
    b.buffer.addCompletedHandler { _ in log.add("second") }
    b.buffer.commit()
    let ended = done.wait(timeout: .now() + 3) == .success
    check(ended && log.words == ["scheduled", "first", "second", "await"], "after all handlers: \(log.words)")
}
print(failed == 0 ? "all good" : "\(failed) FAILED")
exit(failed == 0 ? 0 : 1)
