// Prints "<window id> <owner pid> <owner> <title>" for each on-screen window: tools/vita3k_run.sh captures the
// game's window alone (never the whole screen) by its id. Built by vita3k_run.sh with swiftc.
import CoreGraphics
let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] ?? []
for w in list {
    let id = w[kCGWindowNumber as String] as? Int ?? 0
    let owner = w[kCGWindowOwnerName as String] as? String ?? ""
    let name = w[kCGWindowName as String] as? String ?? ""
    let pid = w[kCGWindowOwnerPID as String] as? Int ?? 0
    print("\(id) \(pid) \(owner) \(name)")
}
