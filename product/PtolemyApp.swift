// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import UniformTypeIdentifiers

/* The machines are always listed; the selected one has one large button whose words say what it does now (Start Tiger, Show Tiger's Window,
 * Continue Installation, Finish Setup); a new machine is made in its own sheet. The window, its look and the sheets: Launcher.swift. */
final class PtolemyApp: NSObject, NSApplicationDelegate, NSWindowDelegate, NSDraggingDestination, NSUserInterfaceValidations,
    NSMenuDelegate
{
    private var window: NSWindow!, library: ProductLibrary!, ui: MainWindow!, form: NewMachineForm?
    private var urls = [URL](), items = [Installation?](), index = 0, installer: URL?, identity: InstallerIdentity?,
        message = ""
    private var busy = false, quitting = false, running: URL?, started: Date?, pendingOpen: URL?, restartPending: URL?
    /* ptolemy:// URLs can arrive before applicationDidFinishLaunching (token/library not ready): queue, handle after launch. */
    private var pendingURLs = [URL]()
    /* Security token for ptolemy:// URI validation (Option D). Every ptolemy:// URL must carry
     * ?token=<value> or it is rejected. Stored in Application Support; generated on first launch.
     * The token can be exposed to AppleScript only when exposeTokenViaAppleScript is on. */
    private var securityToken: String?, exposeTokenViaAppleScript = false
    private weak var tokenFieldRef: NSTextField?
    private let tokenFileName = "security-token"
    private let lock = NSLock()
    private var process: Process?, cancelled = false
    private var resources: ProductResources { ProductResources(root: Bundle.main.resourceURL!) }
    func applicationDidFinishLaunching(_ n: Notification) {
        if let chosen = PtolemyApp.machinesFolderChosen, !directoryExists(chosen) {  // its disk is not connected
            let a = NSAlert()
            a.messageText = "The machines folder is not available"
            a.informativeText = "\(chosen.path)\n\nConnect the disk it is on and open Ptolemy again, or use the default folder."
            a.addButton(withTitle: "Quit")
            a.addButton(withTitle: "Use the Default Folder")
            if a.runModal() == .alertFirstButtonReturn {
                NSApp.terminate(nil)
                return
            }
            UserDefaults.standard.removeObject(forKey: "MachinesFolder")
        }
        do { library = try ProductLibrary(root: PtolemyApp.machinesFolderChosen) } catch {
            NSAlert(error: error).runModal()
            NSApp.terminate(nil)
            return
        }
        NSApp.setActivationPolicy(.regular)
        ui = MainWindow(target: self)
        window = ui.window
        window.delegate = self
        window.center()
        window.setFrameAutosaveName("PtolemyLauncher")
        ui.sidebar.selected = { [weak self] i in self?.select(i) }
        ui.sidebar.moved = { [weak self] from, to in self?.move(from, to) }
        NSApp.mainMenu = mainMenu(target: self)
        /* A second display connected: say how a machine goes on it. */
        var displays = NSScreen.screens.count
        NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main) {
            [weak self] _ in
            defer { displays = NSScreen.screens.count }
            guard NSScreen.screens.count > displays, let name = NSScreen.screens.last?.localizedName else { return }
            self?.state("\(name) connected: a machine shows on it when its Settings say so (Show On).")
        }
        _ = Timer.scheduledTimer(withTimeInterval: 30, repeats: true) { [weak self] _ in self?.updateCard() }
        reload()
        // One-time migration: give every existing .ptolemy machine folder the Finder bundle bit so
        // double-clicking it launches Ptolemy instead of browsing its contents. Newly created folders
        // get the bit in ProductLibrary.create().
        for url in urls { try? setBundleBit(url) }
        // Load or generate the security token for ptolemy:// URI validation.
        securityToken = loadSecurityToken()
        exposeTokenViaAppleScript = loadExposeTokenPref()
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        registerAppleEventHandlers()
        if let url = pendingOpen { pendingOpen = nil; _ = openMachine(url) }
        let queued = pendingURLs; pendingURLs = []
        for url in queued { handleOpenURL(url) }
    }
    private func reload() {
        do {
            let order = UserDefaults.standard.stringArray(forKey: "MachineOrder") ?? []
            urls = try library.list().sorted {  // as the user arranged them; machines not arranged yet go last
                (order.firstIndex(of: $0.lastPathComponent) ?? .max) < (order.firstIndex(of: $1.lastPathComponent) ?? .max)
            }
            items = urls.map { try? Installation.load($0) }
        } catch { show(error) }
        if !urls.indices.contains(index) { index = max(0, urls.count - 1) }
        refresh()
    }
    /* A machine dragged in the list from row `from` to the gap before row `to`; the order is kept for the next start. */
    private func move(_ from: Int, _ to: Int) {
        guard urls.indices.contains(from) else { return }
        let chosen = selected
        let at = to > from ? to - 1 : to
        urls.insert(urls.remove(at: from), at: at)
        items.insert(items.remove(at: from), at: at)
        UserDefaults.standard.set(urls.map { $0.lastPathComponent }, forKey: "MachineOrder")
        index = chosen.flatMap { urls.firstIndex(of: $0) } ?? at
        refresh()
    }
    private func refresh() {
        guard ui != nil else { return }
        ui.sidebar.set(
            urls.indices.map { i -> RowModel in
                let item = items[i]
                let live = running == urls[i]
                let state =
                    live
                    ? "Running"
                    : item?.phase == .ready
                        ? "Stopped" : item?.phase == .toolsPending ? "Setup: step 2 of 3" : "Installing: step 1 of 3"
                return RowModel(
                    guest: item.map { Guest($0.installerIdentity) }, name: item?.name ?? "Unreadable machine",
                    system: item.map { "\(Art.fullName($0.shownIdentity)) (\($0.shownIdentity.build))" } ?? "",
                    state: state, running: live)
            }, selected: index)
        updateCard()
    }
    private func updateCard() {
        guard ui != nil else { return }
        let has = urls.indices.contains(index)
        let live = has && running == urls[index]
        let item: Installation? = has ? items[index] : nil
        var m = StageModel()
        m.busy = busy && running == nil
        m.actionsEnabled = has && !busy
        if let item = item {
            let minutes = started.map { Int(Date().timeIntervalSince($0) / 60) } ?? 0
            let cpu = cpus.first(where: { $0.id == item.cpu })?.name ?? item.cpu
            let card = gpuChoices(item, all: true).first(where: { $0.id == item.card })?.name ?? item.card
            let sys = item.installerIdentity.system
            m.guest = Guest(item.installerIdentity)  // the look follows the selected machine's system
            m.status =
                live
                ? (minutes < 1 ? "Running" : "Running for \(minutes) minute\(minutes == 1 ? "" : "s")")
                : item.phase == .ready
                    ? "Ready"
                    : item.phase == .toolsPending ? "Setup: Ptolemy Tools are next" : "Installation not finished"
            m.name = item.name
            m.system = "\(Art.fullName(item.shownIdentity)) (\(item.shownIdentity.build))"
            m.specs =
                "PowerPC \(cpu) · \(card) · \(item.ram >= 1024 && item.ram % 1024 == 0 ? "\(item.ram / 1024) GB" : "\(item.ram) MB") memory · \(item.diskGiB) GB disk"
            m.primary =
                live
                ? "Show \(sys)’s Window"
                : item.phase == .ready
                    ? "Start \(sys)" : item.phase == .toolsPending ? "Finish Setup" : "Continue Installation"
            m.primaryEnabled = live ? process != nil : !busy
            m.note =
                live
                ? "To stop, shut down from \(sys)’s Apple menu."
                : busy && running != nil ? "Another machine is running." : message
        } else if has {
            m.guest = .tiger
            m.status = "Unreadable"
            m.name = "Unreadable machine"
            m.specs = "This machine’s settings could not be read."
            m.note = message
            m.primary = "Start"
            m.primaryEnabled = false
            m.actionsEnabled = false
        } else {
            m.status = "Welcome"
            m.name = "No machines yet"
            m.specs = "Drop a Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc image onto this window, or choose New Machine…"
            m.note = message
            m.primary = "New Machine…"
            m.primaryEnabled = !busy
        }
        primaryEnabled = m.primaryEnabled
        ui.stage.show(m)
        ui.setPrimary(m.primary, showsWindow: live)
        NSApp.mainMenu?.item(withTitle: "Machine")?.submenu?.item(at: 0)?.title = m.primary
    }
    private var primaryEnabled = true
    /* Menu commands and toolbar items are enabled as the stage's buttons are. */
    func validateUserInterfaceItem(_ item: NSValidatedUserInterfaceItem) -> Bool {
        switch item.action {
        case #selector(primaryAction): return primaryEnabled
        case #selector(newMachine): return !busy && form == nil
        case #selector(settings), #selector(remove): return selected != nil && !busy
        case #selector(duplicate): return selected != nil && !busy && running != selected
        case #selector(reveal): return selected != nil
        case #selector(machinesFolder): return !busy && running == nil && form == nil
        case #selector(machineCommand(_:)), #selector(insertRecent(_:)):
            lock.lock()
            defer { lock.unlock() }
            return process?.isRunning == true
        default: return true
        }
    }
    private var selected: URL? { urls.indices.contains(index) ? urls[index] : nil }
    private func system(_ folder: URL?) -> String {
        folder.flatMap { urls.firstIndex(of: $0) }.flatMap { items[$0]?.installerIdentity.system } ?? "Tiger"
    }
    private func state(_ text: String) {
        DispatchQueue.main.async {
            self.message = text
            self.updateCard()
        }
    }
    private func show(_ error: Error) {
        message = String(describing: error)
        updateCard()
        if let w = window { NSAlert(error: error).beginSheetModal(for: w) }
    }
    private func work(_ body: @escaping () throws -> Void) {
        guard !busy else { return }
        busy = true
        lock.lock()
        cancelled = false
        lock.unlock()
        refresh()
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try body() }
            DispatchQueue.main.async {
                if let restartFolder = self.restartPending {
                    self.restartPending = nil
                    do {
                        try self.run(restartFolder)
                        return  // busy stays true; run() sets running and starts the new engine
                    } catch {
                        self.busy = false
                        self.running = nil
                        self.started = nil
                        self.reload()
                        self.show(error)
                        return
                    }
                }
                self.busy = false
                self.running = nil
                self.started = nil
                self.reload()
                if case .failure(let e) = result { self.show(e) }
                if self.quitting { NSApp.terminate(nil) }
            }
        }
    }
    private func select(_ i: Int) {
        index = i
        message = ""
        updateCard()
    }
    @objc func primaryAction() {
        guard let folder = selected else {
            newMachine()
            return
        }
        if running == folder {
            lock.lock()
            let pid = process?.processIdentifier
            lock.unlock()
            if let pid { _ = NSRunningApplication(processIdentifier: pid)?.activate(options: [.activateAllWindows]) }
            return
        }
        work {
            try self.resources.validate()
            try self.run(folder)
        }
    }
    /* About Ptolemy, with its puzzle: guest/agent/about.h (Objective-C, shared with the engine and Ptolemy Tools). */
    /* The running machine's commands from this window's Machine menu: a distributed notification for the engine's process
     * (guest_window_macos.m, launcherCommand). Disk images and files are chosen here, on this desktop. */
    @objc func machineCommand(_ sender: NSMenuItem) {
        guard let name = sender.representedObject as? String else { return }
        lock.lock()
        let child = process
        lock.unlock()
        guard let pid = child?.processIdentifier, child?.isRunning == true else { return }
        var info: [String: Any] = ["command": name]
        if name == "insert" || name == "files" {
            let panel = NSOpenPanel()
            panel.allowsMultipleSelection = name == "files"
            panel.canChooseDirectories = name == "files"
            panel.prompt = name == "insert" ? "Insert" : "Send"
            panel.message = name == "insert"
                ? "Choose a disk image (.dmg, .img, .iso, .toast, .cdr, .sparseimage) or a .zip archive for \(system(running))."
                : "Choose files or folders to send to \(system(running))."
            guard panel.runModal() == .OK, !panel.urls.isEmpty else { return }
            info["paths"] = panel.urls.map { $0.path }
        }
        DistributedNotificationCenter.default().postNotificationName(
            Notification.Name("org.ptolemy.machine"), object: String(pid), userInfo: info, deliverImmediately: true)
    }
    /* Machine > Recent Disk Images: the images the machines were given lately (the engine keeps the list, PTRecentImages). */
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let paths = (UserDefaults.standard.stringArray(forKey: "RecentDiskImages") ?? []).filter { FileManager.default.fileExists(atPath: $0) }
        for p in paths {
            let i = NSMenuItem(title: (p as NSString).lastPathComponent, action: #selector(insertRecent(_:)), keyEquivalent: "")
            i.target = self
            i.representedObject = p
            i.toolTip = p
            menu.addItem(i)
        }
        if paths.isEmpty { menu.addItem(NSMenuItem(title: "No Recent Disk Images", action: nil, keyEquivalent: "")) }
    }
    /// Machine > Recent Disk Images: asks the running machine's engine to insert this image again.
    @objc func insertRecent(_ sender: NSMenuItem) {
        guard let path = sender.representedObject as? String else { return }
        lock.lock()
        let child = process
        lock.unlock()
        guard let pid = child?.processIdentifier, child?.isRunning == true else { return }
        DistributedNotificationCenter.default().postNotificationName(
            Notification.Name("org.ptolemy.machine"), object: String(pid), userInfo: ["command": "insert", "paths": [path]],
            deliverImmediately: true)
    }
    /* The Dock icon's menu while a machine runs: the commands one most wants without its window. */
    func applicationDockMenu(_ sender: NSApplication) -> NSMenu? {
        lock.lock()
        let live = process?.isRunning == true
        lock.unlock()
        guard live else { return nil }
        let m = NSMenu()
        for (title, name) in [
            ("Show the Machine", "show"), ("Pause or Resume", "pause"), ("Take Screenshot", "screenshot"),
            ("Mute or Unmute Sound", "mute"), ("Full Screen On or Off", "fullscreen"), ("Shut Down", "shutdown"),
        ] {
            let i = NSMenuItem(title: title, action: #selector(machineCommand(_:)), keyEquivalent: "")
            i.target = self
            i.representedObject = name
            m.addItem(i)
        }
        return m
    }
    /* File > Duplicate: a copy of the stopped machine below it in the list (ProductLibrary.duplicate). */
    @objc func duplicate() {
        guard !busy, let folder = selected, running != folder else { return }
        let at = index, shown = urls.map { $0.lastPathComponent }
        work {
            let copy = try self.library.duplicate(folder)
            var order = UserDefaults.standard.stringArray(forKey: "MachineOrder") ?? shown
            if !order.contains(folder.lastPathComponent) { order = shown }
            order.insert(copy.lastPathComponent, at: (order.firstIndex(of: folder.lastPathComponent) ?? order.count - 1) + 1)
            UserDefaults.standard.set(order, forKey: "MachineOrder")
            DispatchQueue.main.async { self.index = at + 1 }
            self.state("Duplicated: the copy shares the disk's space until either machine changes it.")
        }
    }
    /* Report a Problem: a zip on the Desktop with the selected machine's session logs and settings and this Mac's model
     * and system, to attach to an issue on GitHub. Nothing is sent. */
    @objc func report() {
        let fm = FileManager.default
        let f = DateFormatter()
        f.dateFormat = "yyyy-MM-dd 'at' HH.mm.ss"
        let name = "Ptolemy Report \(f.string(from: Date()))"
        let stage = fm.temporaryDirectory.appendingPathComponent(name)
        let desk = fm.urls(for: .desktopDirectory, in: .userDomainMask)[0], zip = desk.appendingPathComponent(name + ".zip")
        var size = 0
        sysctlbyname("hw.model", nil, &size, nil, 0)
        var model = [CChar](repeating: 0, count: max(size, 1))
        sysctlbyname("hw.model", &model, &size, nil, 0)
        var about = "Ptolemy \(Art.version)\nmacOS \(ProcessInfo.processInfo.operatingSystemVersionString)\nMac \(String(cString: model))\n"
        do {
            try? fm.removeItem(at: stage)
            try fm.createDirectory(at: stage, withIntermediateDirectories: true)
            defer { try? fm.removeItem(at: stage) }
            if let folder = selected, let i = urls.firstIndex(of: folder) {
                about += "Machine: \(items[i]?.name ?? "?"), \(system(folder))\(running == folder ? ", running" : "")\n"
                for file in ["installation.json", "session.log", "session-previous.log"]
                where fm.fileExists(atPath: folder.appendingPathComponent(file).path) {
                    try fm.copyItem(at: folder.appendingPathComponent(file), to: stage.appendingPathComponent(file))
                }
            }
            try about.write(to: stage.appendingPathComponent("about.txt"), atomically: true, encoding: .utf8)
            _ = try command("/usr/bin/ditto", ["-c", "-k", "--keepParent", stage.path, zip.path])
        } catch {
            show(error)
            return
        }
        let a = NSAlert()
        a.messageText = "The report is on your Desktop"
        a.informativeText = "\(zip.lastPathComponent) holds the selected machine’s session logs and settings and this Mac’s model and macOS version. Nothing has been sent: attach it to a new issue on GitHub and describe what happened."
        a.addButton(withTitle: "Open GitHub")
        a.addButton(withTitle: "Show in Finder")
        a.addButton(withTitle: "Done")
        a.beginSheetModal(for: window) {
            if $0 == .alertFirstButtonReturn { NSWorkspace.shared.open(URL(string: "https://github.com/dadanobel/ptolemy/issues/new")!) }
            if $0 == .alertSecondButtonReturn { NSWorkspace.shared.activateFileViewerSelecting([zip]) }
        }
    }
    @objc func about() {
        (NSClassFromString("PTAboutView") as AnyObject?)?.perform(NSSelectorFromString("showPtolemy:"), with: Art.version)
    }
    @objc func aboutWeb() {
        let a = NSAlert()
        a.messageText = "Web pages in older systems"
        a.informativeText =
            "The browsers of older Mac systems can no longer open most of today’s secure sites. To help them, your Mac fetches http:// pages for them over a secure HTTPS connection whenever the site offers one, and adjusts them a little (links, newer picture formats) so the old browsers can show them. All of this happens on this Mac and nothing is sent anywhere else: the sites are reached the same way as when you browse on your Mac. Browsers that handle https:// themselves, such as PowerFox, connect directly."
        a.beginSheetModal(for: window)
    }
    @objc func reveal() { if let f = selected { NSWorkspace.shared.activateFileViewerSelecting([f]) } }
    /* File > Machines Folder… (asked on GitHub: the machines' disks on an external disk): the folder whose machines are
     * listed and where new ones are made - Application Support's, or one chosen here (MachinesFolder). Machines already
     * made stay where they are: the Finder moves them, with Ptolemy quit. */
    static var machinesFolderChosen: URL? {
        UserDefaults.standard.string(forKey: "MachinesFolder").map { URL(fileURLWithPath: $0, isDirectory: true) }
    }
    /// Machines Folder...: where the machines are listed and made; the user can choose another folder (an external disk
    /// too) or go back to the default.
    @objc func machinesFolder() {
        guard !busy, running == nil, form == nil else { return }
        let a = NSAlert()
        a.messageText = "Machines Folder"
        a.informativeText =
            "Ptolemy lists the machines in this folder and makes new ones in it:\n\(library.root.path)\n\n"
            + "It can be on an external disk: keep that disk connected while its machines run. Machines already made "
            + "stay where they are; to move one, quit Ptolemy and drag its .ptolemy folder to the new folder in the Finder."
        a.addButton(withTitle: "Choose Another Folder…")
        a.addButton(withTitle: "Cancel")
        if PtolemyApp.machinesFolderChosen != nil { a.addButton(withTitle: "Use the Default Folder") }
        a.beginSheetModal(for: window) { r in
            if r == .alertThirdButtonReturn { self.useMachinesFolder(nil) }
            guard r == .alertFirstButtonReturn else { return }
            DispatchQueue.main.async {  // after the alert's sheet has gone
                let p = NSOpenPanel()
                p.canChooseFiles = false
                p.canChooseDirectories = true
                p.canCreateDirectories = true
                p.allowsMultipleSelection = false
                p.prompt = "Use This Folder"
                p.message = "Choose the folder for Ptolemy's machines"
                p.directoryURL = self.library.root
                p.beginSheetModal(for: self.window) { if $0 == .OK, let url = p.url { self.useMachinesFolder(url) } }
            }
        }
    }
    /// Lists and makes machines in this folder from now on, and remembers it.
    private func useMachinesFolder(_ url: URL?) {  // nil: Application Support's
        do {
            let next = try ProductLibrary(root: url)
            UserDefaults.standard.set(url.map { _ in next.root.path }, forKey: "MachinesFolder")
            library = next
            index = 0
            reload()
            state("Machines folder: \(next.root.path)")
        } catch { show(error) }
    }
    /* Logs: ~/Library/Logs/Ptolemy (Console lists it too) gets a link named after each machine to its session logs,
     * which stay in the machine's folder; the links are made anew each time, so renamed and removed machines follow. */
    @objc func logs() {
        let fm = FileManager.default
        let dir = fm.urls(for: .libraryDirectory, in: .userDomainMask)[0].appendingPathComponent("Logs/Ptolemy")
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        for name in (try? fm.contentsOfDirectory(atPath: dir.path)) ?? []
        where (try? fm.destinationOfSymbolicLink(atPath: dir.appendingPathComponent(name).path)) != nil {
            try? fm.removeItem(at: dir.appendingPathComponent(name))  // only links: anything else there is not ours
        }
        for (url, item) in zip(urls, items) {
            let name = (item?.name ?? "Machine").replacingOccurrences(of: "/", with: ":")
            for (file, suffix) in [("session.log", ""), ("session-previous.log", " (previous run)")]
            where fm.fileExists(atPath: url.appendingPathComponent(file).path) {
                let target = url.appendingPathComponent(file)
                if (try? fm.createSymbolicLink(at: dir.appendingPathComponent(name + suffix + ".log"), withDestinationURL: target)) == nil {
                    let id = url.deletingPathExtension().lastPathComponent.prefix(8)  // two machines of one name
                    try? fm.createSymbolicLink(at: dir.appendingPathComponent("\(name) \(id)\(suffix).log"), withDestinationURL: target)
                }
            }
        }
        NSWorkspace.shared.open(dir)
    }
    /* New machine: its own sheet (install image, name, disk size). */
    @objc func newMachine() {
        guard !busy, form == nil else { return }
        installer = nil
        identity = nil
        let f = NewMachineForm()
        f.choose = { [weak self] in self?.pick() }
        f.create = { [weak self] in self?.create() }
        f.cancel = { [weak self] in self?.closeSheet() }
        form = f
        window.beginSheet(f.window)
    }
    private func closeSheet() {
        if let f = form {
            window.endSheet(f.window)
            form = nil
        }
    }
    private func pick() {
        guard !busy else { return }
        let p = NSOpenPanel()
        p.title = "Choose a PowerPC Mac OS 9, Jaguar, Panther, Tiger or Leopard Install Disc Image"
        p.allowedContentTypes = [.diskImage, UTType(filenameExtension: "iso") ?? .data]
        p.allowsMultipleSelection = false
        p.beginSheetModal(for: form?.window ?? window) { if $0 == .OK, let url = p.url { self.choose(url) } }
    }
    private func choose(_ url: URL) {
        guard !busy else { return }
        form?.chosen.stringValue = "Checking \(url.lastPathComponent)…"
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                try regular(url)
                let identity: InstallerIdentity
                if let classic = try? os9Installer(url) {
                    identity = classic  // HFS Standard: never attached (macOS mounts none)
                } else {
                    let image = try ImageMount(image: url, readOnly: true)
                    identity = try validateSystemVolume(image.volume)
                    try image.close()
                }
                DispatchQueue.main.async {
                    self.installer = url
                    self.identity = identity
                    guard let f = self.form else { return }
                    f.slider.maxValue = Double(maxDiskGiB(identity))  // Mac OS 9: 128
                    f.slider.doubleValue = min(f.slider.doubleValue, f.slider.maxValue)
                    f.diskLabel.stringValue = "\(Int(f.slider.doubleValue)) GB"
                    if ["Tiger", "Leopard", "Panther", "Jaguar", "Puma", "Cheetah", "Mac OS 9"].contains(f.name.stringValue) {
                        f.name.stringValue = identity.system
                    }
                    f.chosen.stringValue = "\(Art.fullName(identity)) (\(identity.build)) for PowerPC · \(url.lastPathComponent)"
                        + (identity.early  // owner 9.12: say so before the machine is made
                            ? "\nExperimental: not tuned, and not for everyday use - limited acceleration, no Ptolemy Tools." : "")
                }
            } catch {
                DispatchQueue.main.async {
                    self.form?.chosen.stringValue = "Not a PowerPC Mac OS 9, Jaguar, Panther, Tiger or Leopard install disc: \(error)"
                }
            }
        }
    }
    private func create() {
        guard let url = installer, let identity = identity, let f = form else {
            pick()
            return
        }
        var item = Installation(installer: url.path, installerIdentity: identity)
        item.name = f.name.stringValue
        item.diskGiB = min(Int(f.slider.doubleValue), maxDiskGiB(identity))
        if identity.classic || identity.early || ["Panther", "Jaguar"].contains(identity.system) {  // as run: 7455/512 MB, 7400/1024 MB, 7400/512 MB
            item.cpu = identity.classic ? "7455" : "7400"
            item.ram = identity.classic || identity.early ? 512 : 1024
        }  // the display follows the screen (environment)
        closeSheet()
        work {
            try self.resources.validate()
            self.state("Creating the \(identity.system) disk…")
            let folder = try self.library.create(item)
            DispatchQueue.main.async {
                self.reload()
                if let i = self.urls.firstIndex(of: folder) {
                    self.index = i
                    self.refresh()
                }
            }
            try self.run(folder)
        }
    }
    private func run(_ folder: URL) throws {
        let lease = try ProductLock(folder)
        defer { withExtendedLifetime(lease) {} }
        var item = try Installation.load(folder)
        while true {
            lock.lock()
            let cancel = cancelled
            lock.unlock()
            if cancel { return }
            if item.phase == .toolsPending && item.installerIdentity.classic {
                state("Preparing Mac OS 9…")
                do {
                    let target = try ImageMount(
                        image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    try disableEnergySaver(target.volume)
                    if FileManager.default.fileExists(atPath: resources.classicTools.path) {
                        try resources.installClassic(target.volume)
                        item.toolsDigest = try resources.toolsDigest(item.installerIdentity)
                    }
                    item.bootPartition = target.partition ?? item.bootPartition
                    try target.close()
                } catch {
                    throw InstallError(
                        "Mac OS 9's disk could not be prepared: \(error). The disk is kept; Settings can resume the installer."
                    )
                }
                try check(item.bootPartition != nil, "Mac OS 9's disk has no partition to start from")
                item.phase = .ready
                try item.save(folder)
                continue
            }
            if item.phase == .toolsPending && (try? resources.toolsDigest(item.installerIdentity)) == nil {  // no Tools medium for it
                item.phase = .ready
                try item.save(folder)
                continue
            }
            if item.phase == .toolsPending {
                state("Installing Ptolemy Tools…")
                let medium = try ImageMount(image: resources.medium(item.installerIdentity), readOnly: true)
                do {
                    let target = try ImageMount(
                        image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    try ToolsPreinstaller.install(volume: target.volume, medium: medium.volume)
                    item.systemIdentity = try? validateSystemVolume(target.volume, installer: false)
                    item.toolsDigest = try? resources.toolsDigest(item.installerIdentity)
                    try target.close()
                    try medium.close()
                } catch {
                    throw InstallError(
                        "Ptolemy Tools could not be installed: \(error). Finish Setup tries this step again; Settings can resume an unfinished installation; the disk is kept."
                    )
                }
                item.phase = .ready
                try item.save(folder)
                continue
            }
            var optical: ImageMount?
            let shadow = folder.appendingPathComponent("installer.shadow")
            if item.phase == .installer && !item.installerIdentity.classic {  // Mac OS 9's CD goes to the engine as a file
                state("Opening the \(item.installerIdentity.system) installer…")
                optical = try openInstaller(item, shadow: shadow)
                _ = try validateSystemVolume(optical!.volume)
            }
            try ImageMount.requireDetached(folder.appendingPathComponent("Tiger.sparsebundle"))
            /* Silent Tools update (owner, 17.11): a machine whose disk has other Tools than this Ptolemy carries gets them
             * before it starts - the files on the disk now, the guest's own install at the next login, with no question. A
             * failure only leaves the earlier Tools: the machine starts anyway. Before ensureBundleV1: a writable attach. */
            if item.phase == .ready, let digest = try? resources.toolsDigest(item.installerIdentity), item.toolsDigest != digest {
                state("Updating Ptolemy Tools…")
                do {
                    _ = try updateTools(folder, &item, resources)
                    state("")
                } catch {
                    state("Ptolemy Tools were not updated (\(error)); \(item.installerIdentity.system) starts with the Tools it has.")
                }
            }
            if item.phase == .ready, item.installerIdentity.classic, item.displayCard != item.card {  // b6-c322
                do {
                    let target = try ImageMount(image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    defer { try? target.close() }
                    try resetClassicDisplays(target.volume)
                    try target.close()
                    item.displayCard = item.card
                    try item.save(folder)
                } catch {
                    state("Mac OS 9's display settings were not reset (\(error)); it starts with the ones it has.")
                }
            }
            if item.phase == .ready, try ensureBundleV1(folder.appendingPathComponent("Tiger.sparsebundle")) {
                state("The disk had been opened in Finder; Ptolemy converted it back.")
            }
            if !item.installerIdentity.classic, (try? nativeJournal(folder.appendingPathComponent("Tiger.sparsebundle"))) == true {
                state("The disk's journal had been written by this Mac; Ptolemy put it back in the PowerPC byte order.")
            }
            let child = Process()
            if item.installerIdentity.classic {
                try regular(resources.v5Firmware)
                try regular(resources.v5Driver)
            }
            child.executableURL = resources.engine
            child.arguments = resources.arguments(
                item, folder,
                cd: item.phase == .installer && item.installerIdentity.classic
                    ? item.installer : optical.map { $0.device.replacingOccurrences(of: "/dev/disk", with: "/dev/rdisk") })
            child.environment = resources.environment(item.phase, item, screen: hostScreen(item.screenName))
            child.environment?["PT_GUEST_SYSTEM"] = item.installerIdentity.system  // the engine's menus and messages name it
            child.environment?["PT_PRODUCT_VERSION"] = Art.version  // the engine's About Ptolemy
            let (logURL, log) = try openSessionLog(folder)
            child.standardOutput = log
            child.standardError = log
            child.standardInput = FileHandle.nullDevice
            lock.lock()
            if cancelled {
                lock.unlock()
                try? log.close()
                return
            }
            do {
                try child.run()
                process = child
                lock.unlock()
            } catch {
                process = nil
                lock.unlock()
                try? log.close()
                throw error
            }
            DispatchQueue.main.async {
                self.running = folder
                self.started = Date()
                self.message = ""
                self.refresh()
            }
            state(
                item.phase == .installer
                    ? "Complete the installation in \(item.installerIdentity.system); setup continues after Restart."
                    : "")
            child.waitUntilExit()
            try log.close()
            lock.lock()
            process = nil
            let stop = cancelled
            lock.unlock()
            try optical?.close()
            try? FileManager.default.removeItem(at: shadow)
            DispatchQueue.main.async {
                self.running = nil
                self.started = nil
                self.refresh()
            }
            if stop { return }
            if item.phase == .installer && item.installerIdentity.classic && child.terminationReason == .exit
                && [0, 95].contains(child.terminationStatus) && os9Installed(folder)
            {  // Mac OS 9's installer may end with Shut Down as well as with Restart
                item.phase = .toolsPending
                try item.save(folder)
                continue
            }
            if child.terminationReason == .exit && child.terminationStatus == 95 && item.phase == .installer {
                item.phase = .toolsPending
                try item.save(folder)
                continue
            }
            try check(
                child.terminationReason == .exit && child.terminationStatus == 0,
                "\(item.installerIdentity.system) stopped unexpectedly. The disk is kept; see \(logURL.lastPathComponent)."
            )
            if item.phase == .ready, let id = try? installedIdentity(folder),
                id.version != item.systemIdentity?.version || id.build != item.systemIdentity?.build
            {
                item.systemIdentity = id  // an update installed in the guest shows in the window
                try? item.save(folder)
            }
            try? FileManager.default.removeItem(at: folder.appendingPathComponent("Tiger-v2.sparsebundle"))  // U1: started and stopped normally
            state(item.phase == .ready ? "" : "Installation paused. Continue Installation resumes it.")
            return
        }
    }
    @objc func settings() {
        guard !busy, let folder = selected else { return }
        do {
            var item = try Installation.load(folder)
            let (alert, profile, screen, cpu, gpu, vram, ram, disk, display, upscale, scale,
                 exposeToken, generateToken, tokenField) = settingsAlert(item)
            /* Show the current security token in the settings alert. */
            tokenField.stringValue = securityToken ?? ""
            tokenFieldRef = tokenField
            exposeToken.state = exposeTokenViaAppleScript ? .on : .off
            generateToken.target = self
            generateToken.action = #selector(settingsGenerateToken)
            alert.beginSheetModal(for: window) { response in
                if response == .alertThirdButtonReturn {
                    self.work {
                        do {
                            let lease = try ProductLock(folder)
                            defer { withExtendedLifetime(lease) {} }
                            item.phase = .installer
                            try item.save(folder)
                        }
                        try self.resources.validate()
                        try self.run(folder)
                    }
                    return
                }
                guard response == .alertFirstButtonReturn else { return }
                item.cpu = cpuChoices(item)[cpu.indexOfSelectedItem].id
                let card = gpu.selectedItem?.representedObject as? String ?? item.card
                item.gpu = card == gpuChoices(item)[0].id ? nil : card  // nil follows the default
                item.vram = nil
                if let v = vram.selectedItem?.representedObject as? Int, v != item.videoMemory { item.vram = v }  // nil: the default
                item.ram = Int(ram.titleOfSelectedItem!)!
                item.display = display.indexOfSelectedItem > 0 ? displayModes[display.indexOfSelectedItem] : nil
                item.profile = displayProfiles[profile.indexOfSelectedItem]
                let shown = screen.titleOfSelectedItem
                item.screenName = NSScreen.screens.count < 2 || shown == NSScreen.main?.localizedName ? nil : shown
                item.upscale = upscale.state == .on
                let chosen = renderScales[scale.indexOfSelectedItem]
                item.renderScale = chosen == defaultRenderScale ? nil : chosen  // nil follows the default
                let limit = max(maxDiskGiB(item.installerIdentity), item.diskGiB)
                guard let size = Int(disk.stringValue), size >= item.diskGiB && size <= limit else {
                    self.show(InstallError("Disk size must stay the same or increase, up to \(limit) GB"))
                    return
                }
                self.work {
                    if size > item.diskGiB {
                        self.state("Growing a cloned disk; keeping a recovery copy…")
                        try self.library.resize(folder, to: size, settings: item)
                    } else {
                        let lease = try ProductLock(folder)
                        defer { withExtendedLifetime(lease) {} }
                        try item.save(folder)
                    }
                    self.state("Settings saved.")
                }
                /* Save app-level remote access preferences. */
                let expose = exposeToken.state == .on
                if expose != self.exposeTokenViaAppleScript {
                    self.exposeTokenViaAppleScript = expose
                    self.saveExposeTokenPref(expose)
                }
            }
        } catch { show(error) }
    }

    /* Generate a new random security token immediately. Called from the settings alert's "Generate New Token" button. */
    @objc func settingsGenerateToken() {
        let newToken = self.generateNewToken()
        self.tokenFieldRef?.stringValue = newToken
        self.state("New security token generated: \(newToken)")
    }
    @objc func remove() {
        guard !busy, let folder = selected else { return }
        let a = NSAlert()
        a.messageText = "Move this \(system(folder)) machine to the Trash?"
        a.informativeText = "Its disk and saved files go to the Mac’s Trash. Your install DVD image is kept."
        a.addButton(withTitle: "Move to Trash")
        a.addButton(withTitle: "Cancel")
        a.beginSheetModal(for: window) {
            if $0 == .alertFirstButtonReturn {
                self.work {
                    try self.library.trash(folder)
                    self.state("Moved to the Trash.")
                }
            }
        }
    }
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard busy else { return .terminateNow }
        let sys = system(running)
        let a = NSAlert()
        a.messageText = "Shut down \(sys) and quit Ptolemy?"
        a.informativeText =
            "\(sys) shuts down as from its Apple menu; its applications may ask you to save first. Ptolemy quits when \(sys) has stopped."
        a.addButton(withTitle: "Shut Down and Quit")
        a.addButton(withTitle: "Cancel")
        // SIGHUP asks Tiger to shut down (stand_window_macos.m); SIGTERM would stop it at once and lose its unwritten data.
        if a.runModal() == .alertFirstButtonReturn {
            quitting = true
            lock.lock()
            cancelled = true
            let child = process
            lock.unlock()
            if child?.isRunning == true { kill(child!.processIdentifier, SIGHUP) }
            state("Waiting for \(sys) to shut down…")
        }
        return .terminateCancel
    }
    /* An install image dropped anywhere on the window starts a new machine with it. */
    private func droppedImage(_ info: NSDraggingInfo) -> URL? {
        let urls =
            info.draggingPasteboard.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true])
            as? [URL]
        return urls?.count == 1 && !busy ? urls?[0] : nil
    }
    func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        guard droppedImage(sender) != nil else { return [] }
        ui.stage.dropTarget = true
        return .copy
    }
    func draggingExited(_ sender: NSDraggingInfo?) { ui.stage.dropTarget = false }
    func draggingEnded(_ sender: NSDraggingInfo) { ui.stage.dropTarget = false }
    func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        ui.stage.dropTarget = false
        guard let url = droppedImage(sender) else { return false }
        newMachine()
        choose(url)
        return true
    }
    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if busy {
            NSApp.terminate(nil)
            return false
        }
        NSApp.terminate(nil)
        return true
    }

    /* A .ptolemy folder opened from Finder (double-click, or passed at launch) runs its machine inside Ptolemy. */
    func application(_ app: NSApplication, openFile filename: String) -> Bool {
        let url = URL(fileURLWithPath: filename)
        guard url.pathExtension == "ptolemy" else { return false }
        /* The library and window exist only after applicationDidFinishLaunching. A folder opened at launch
         * is remembered and opened once the UI is up. */
        guard window != nil else {
            pendingOpen = url
            return true
        }
        return openMachine(url)
    }

    /* ptolemy:// URLs. The operator is the URL host: ptolemy://pause?..., or ?action=pause.
     * Every URL must carry ?token=<security token> (Option D). A machine is named by ?machine=
     * or ?path= (a .ptolemy folder path or a library machine name); when omitted, the running
     * (else selected) machine is meant. send/get payloads use ?host=/?guest= (see docs/uri-control.md);
     * as a fallback, a ?path= that is not a .ptolemy machine is taken as the payload file path.
     * There is no Apple-event reply here (application(_:open:) gets bare URLs), so results go to
     * the window message or an alert. URLs arriving before launch are queued in pendingURLs. */
    func application(_ app: NSApplication, open urls: [URL]) {
        for url in urls where url.scheme == "ptolemy" {
            guard window != nil else { pendingURLs.append(url); continue }
            handleOpenURL(url)
        }
    }

    /* Handle one ptolemy:// URL. Returns the result text via show()/message; see handleOpenURLResult. */
    private func handleOpenURL(_ url: URL) {
        let components = URLComponents(url: url, resolvingAgainstBaseURL: false)
        func q(_ name: String) -> String? {
            components?.queryItems?.first(where: { $0.name == name })?.value
        }
        func qAll(_ name: String) -> [String] {
            components?.queryItems?.filter { $0.name == name }.map { $0.value ?? "" } ?? []
        }
        func qInt(_ name: String, _ fallback: Int) -> Int {
            q(name).flatMap { Int($0) } ?? fallback
        }
        /* Query values use x-www-form-urlencoding: '+' means space; percent escapes are URLComponents'
         * job, except it leaves '+' alone. Paths in ?host=/?guest=/?path= need the same treatment. */
        func decode(_ s: String?) -> String? {
            guard var s = s else { return nil }
            if s.contains("+") { s = s.replacingOccurrences(of: "+", with: " ") }
            if s.contains("%") { s = s.removingPercentEncoding ?? s }
            return s
        }
        /* Payload paths from form-encoded URLs may carry '+' for a space; prefer the spaced path when it exists. */
        func plusPath(_ s: String?) -> String? {
            guard let s = s else { return nil }
            if s.contains("+"), !FileManager.default.fileExists(atPath: s) {
                let spaced = s.replacingOccurrences(of: "+", with: " ")
                if FileManager.default.fileExists(atPath: spaced) { return spaced }
            }
            return s
        }
        /* Operator: host part (ptolemy://pause) or ?action=. ptolemy:///tmp/file has neither: an error, not an open. */
        let action = (url.host.flatMap { $0.isEmpty ? nil : $0.lowercased() })
            ?? q("action")?.lowercased()
        guard let action = action, !action.isEmpty else {
            show(InstallError("Invalid ptolemy:// URL \(url.absoluteString): expected ptolemy://<operator>?… (open, pause, resume, shut-down, stop, restart, agent, send, get, clipboard, machine)"))
            return
        }
        guard validateToken(url) else {
            show(InstallError("Rejected ptolemy:// URL: missing or invalid security token (add ?token=…)."))
            return
        }
        let pathQ = q("path"), machineQ = q("machine")
        let pathAsMachine = pathQ.flatMap { machine(namedOrPath: $0) }
        let pathAsFile = pathQ.flatMap { machine(namedOrPath: $0) == nil ? $0 : nil }
        /* Explicit ?machine= must resolve; ?path=/ ?machine= otherwise resolve, else running/selected. */
        let specified: URL?
        if machineQ != nil {
            specified = machineQ.flatMap { machine(namedOrPath: $0) }
            if specified == nil {
                show(InstallError("No such .ptolemy machine: \(machineQ!)"))
                return
            }
        } else {
            specified = pathAsMachine
        }
        let result: String
        switch action {
        case "open":
            let text = machineQ ?? pathQ ?? (url.path.isEmpty ? nil : url.path)
            if let folder = text.flatMap({ machine(namedOrPath: $0) }) {
                result = coreOpen(folder, reportErrors: false)
            } else if let text = text, !text.isEmpty {
                result = "Error: No such .ptolemy machine: \(text)"
            } else {
                result = "Error: open needs ?path=<machine.ptolemy> (or ?machine=)."
            }
        case "pause", "resume", "shut-down", "stop":
            let sig: Int32 = action == "pause" ? SIGUSR1 : action == "resume" ? SIGUSR2 : action == "shut-down" ? SIGHUP : SIGTERM
            let label = action == "pause" ? "Pause" : action == "resume" ? "Resume" : action == "shut-down" ? "Shut down" : "Stop"
            if let pathQ = pathQ, machineQ == nil, specified == nil, pathAsFile != nil {
                result = "Error: No such .ptolemy machine: \(pathQ)"
            } else {
                result = coreSignal(sig, label, specifiedFolder: specified)
            }
        case "restart":
            let target = specified ?? running ?? selected
            result = target.map { coreRestart($0, specifiedFolder: specified) }
                ?? "Error: restart needs a machine (?machine=/ ?path=, or a running/selected machine)."
        case "agent":
            if let err = specifiedError(specified, machineQ: machineQ, pathQ: pathQ) { result = err } else {
                switch q("op") ?? "status" {
                case "status": result = coreAgentStatus(specifiedFolder: specified)
                case "command":
                    var argv = qAll("argv")
                    if argv.isEmpty, let text = q("command") {
                        argv = text.split(separator: " ", omittingEmptySubsequences: true).map(String.init)
                    }
                    result = argv.isEmpty
                        ? "Error: agent?op=command needs argv= parameters (repeat argv= per argument)."
                        : coreAgentCommand(argv, timeout: qInt("timeout", 10), specifiedFolder: specified)
                default: result = "Error: Unknown agent op \(q("op") ?? ""). Use op=status or op=command."
                }
            }
        case "send":
            let hostFile = plusPath(q("host") ?? q("file") ?? pathAsFile ?? (url.path.isEmpty ? nil : url.path))
            if let err = specifiedError(specified, machineQ: machineQ, pathQ: pathQ, payloadPath: pathAsFile) {
                result = err
            } else if let hostFile = hostFile, !hostFile.isEmpty {
                result = coreSend(hostPath: hostFile, guestName: q("guest") ?? q("name"),
                                  timeout: qInt("timeout", 60), specifiedFolder: specified)
            } else {
                result = "Error: send needs ?host=<absolute host file or folder path>."
            }
        case "get":
            let guestFile = q("guest") ?? q("file") ?? pathAsFile ?? (url.path.isEmpty ? nil : url.path)
            if let err = specifiedError(specified, machineQ: machineQ, pathQ: pathQ, payloadPath: pathAsFile) {
                result = err
            } else if let guestFile = guestFile, !guestFile.isEmpty {
                result = coreGet(guestPath: guestFile,
                                 hostDirectory: q("host") ?? q("destination") ?? q("hostDirectory"),
                                 timeout: qInt("timeout", 60), specifiedFolder: specified)
            } else {
                result = "Error: get needs ?guest=<absolute guest file or folder path>."
            }
        case "clipboard":
            if let err = specifiedError(specified, machineQ: machineQ, pathQ: pathQ) {
                result = err
            } else if let text = q("text") ?? q("data") {
                result = coreClipboard(text, timeout: qInt("timeout", 10), specifiedFolder: specified)
            } else {
                result = "Error: clipboard needs a ?text= parameter."
            }
        case "machine":
            result = specifiedError(specified, machineQ: machineQ, pathQ: pathQ)
                ?? coreMachineInfo(specifiedFolder: specified)
        case "eject-cd", "fullscreen-on", "fullscreen-off":
            result = "Error: \(action) is an engine UI control and is not available from outside Ptolemy."
        default:
            result = "Error: Unknown ptolemy:// operator: \(action). Use open, pause, resume, shut-down, stop, restart, agent, send, get, clipboard or machine."
        }
        if result.hasPrefix("Error:") {
            show(InstallError(String(result.dropFirst("Error: ".count)).trimmingCharacters(in: .whitespaces)))
        } else {
            message = result
            updateCard()
        }
    }

    /* A ?path= meant as the machine that does not resolve is an error, unless it was taken as a send/get payload. */
    private func specifiedError(_ specified: URL?, machineQ: String?, pathQ: String?, payloadPath: String? = nil) -> String? {
        if machineQ != nil { return specified == nil ? "Error: No such .ptolemy machine: \(machineQ!)" : nil }
        if pathQ != nil, specified == nil, payloadPath == nil { return "Error: No such .ptolemy machine: \(pathQ!)" }
        return nil
    }

    /* Shared operations behind both entry points. Each returns result text ("Error: …" on
     * failure); the URL handler shows it, Apple-event handlers reply with it. One engine
     * process exists at a time, so the agent socket is window.<enginePID> regardless of folder. */

    private func coreOpen(_ folder: URL, reportErrors: Bool) -> String {
        openMachine(folder, reportErrors: reportErrors) ? "Opened \(folder.lastPathComponent)" : "Error: could not open \(folder.lastPathComponent)"
    }

    /* Signal the engine. A specified machine must be the running one; unspecified means the running machine. */
    private func coreSignal(_ sig: Int32, _ label: String, specifiedFolder: URL?) -> String {
        if let folder = specifiedFolder {
            guard running == folder else { return "Error: \(folder.lastPathComponent) is not running." }
        } else if running == nil {
            return "Error: No machine is running."
        }
        return signalEngine(sig) ? "\(label) sent" : "Error: Cannot signal the engine process."
    }

    private func coreRestart(_ folder: URL, specifiedFolder: URL?) -> String {
        guard running == folder else { return "Error: \(folder.lastPathComponent) is not running; nothing to restart." }
        return restartMachine(folder) ? "Restarting \(folder.lastPathComponent)" : "Error: Cannot signal the engine process."
    }

    /* The agent client for the running machine, or the reason there is none. A specified
     * machine other than the running one is an error: its socket does not exist. */
    private func agentClient(specifiedFolder: URL?) -> (AgentClient?, String?) {
        if let folder = specifiedFolder, running != folder {
            return (nil, "Error: \(folder.lastPathComponent) is not running; the agent socket belongs to the running machine.")
        }
        guard let socketPath = agentSocketPath() else {
            return (nil, "Error: No machine running; agent socket not available (start a machine first).")
        }
        return (AgentClient(socketPath: socketPath), nil)
    }

    private func coreAgentStatus(specifiedFolder: URL?) -> String {
        let (client, err) = agentClient(specifiedFolder: specifiedFolder)
        if let err = err { return err }
        if let text = client!.status() { return text.trimmingCharacters(in: .whitespacesAndNewlines) }
        return "Error: The guest agent is not responding (is Ptolemy Agent enabled inside Mac OS X?)."
    }

    private func coreAgentCommand(_ argv: [String], timeout: Int, specifiedFolder: URL?) -> String {
        let (client, err) = agentClient(specifiedFolder: specifiedFolder)
        if let err = err { return err }
        guard let result = client!.command(argv: argv, seconds: timeout) else {
            return "Error: The guest agent did not answer (is it enabled inside Mac OS X?)."
        }
        var output = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
        if result.exitStatus != 0 { output += "\n[exit \(result.exitStatus)]" }
        return output.isEmpty ? "[exit \(result.exitStatus)]" : output
    }

    private func coreSend(hostPath: String, guestName: String?, timeout: Int, specifiedFolder: URL?) -> String {
        let (client, err) = agentClient(specifiedFolder: specifiedFolder)
        if let err = err { return err }
        return client!.sendPath(hostPath: hostPath, guestName: guestName, seconds: timeout)
            ? "Sent \(URL(fileURLWithPath: hostPath).lastPathComponent) to the guest"
            : "Error: Could not send \(hostPath) (is the agent enabled inside Mac OS X?, name ≤255 bytes, file ≤4 GB; folders are tarred first)."
    }

    private func coreGet(guestPath: String, hostDirectory: String?, timeout: Int, specifiedFolder: URL?) -> String {
        let (client, err) = agentClient(specifiedFolder: specifiedFolder)
        if let err = err { return err }
        /* The engine only publishes into a directory it owns and can realpath(); ~/Desktop is that
         * directory. ~/Downloads is not used as a default for get: it is not owned by the engine. */
        let dir = hostDirectory ?? FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Desktop").path
        return client!.getPath(guestPath: guestPath, hostDirectory: dir, seconds: timeout)
            ? "Received \(guestPath) into \(dir)"
            : "Error: Could not receive \(guestPath) (is the agent enabled inside Mac OS X?, path ≤4 KB, file ≤4 GB; folders are tarred first)."
    }

    private func coreClipboard(_ text: String, timeout: Int, specifiedFolder: URL?) -> String {
        let (client, err) = agentClient(specifiedFolder: specifiedFolder)
        if let err = err { return err }
        return client!.clipboard(text: text, seconds: timeout)
            ? "Guest pasteboard set"
            : "Error: Could not set the pasteboard (empty or >1 MiB text, or agent not enabled inside Mac OS X?)."
    }

    private func coreMachineInfo(specifiedFolder: URL?) -> String {
        coreAgentCommand(["/Ptolemy/machine"], timeout: 10, specifiedFolder: specifiedFolder)
    }

    /* The engine's agent socket: ~/.ptolemy-agent/window.<enginePID>. Only valid while a machine runs. */
    private func agentSocketPath() -> String? {
        guard let pid = enginePID() else { return nil }
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        return home + "/.ptolemy-agent/window.\(pid)"
    }

    /* Find a library machine folder for a path given in a ptolemy:// URL. */
    private func machineFolder(for path: String) -> URL? {
        /* Query values from ptolemy:// URLs may be percent-encoded (e.g. %2F for '/'), and
         * application/x-www-form-urlencoded uses '+' for a space. Both must be decoded. */
        var text = path
        if text.contains("+") { text = text.replacingOccurrences(of: "+", with: " ") }
        if text.contains("%") { text = text.removingPercentEncoding ?? text }
        let candidate = URL(fileURLWithPath: text)
        if let i = urls.firstIndex(of: candidate) { return urls[i] }
        let resolved = candidate.resolvingSymlinksInPath().standardizedFileURL
        if let i = urls.firstIndex(where: { $0.resolvingSymlinksInPath().standardizedFileURL == resolved }) {
            return urls[i]
        }
        if candidate.pathExtension == "ptolemy", (try? Installation.load(candidate)) != nil {
            return candidate
        }
        return nil
    }

    /* Resolve a machine by absolute path, library folder name ("Tiger.ptolemy"), or bare name ("Tiger").
     * Form-encoded URLs carry '+' for a space, which URLComponents leaves literal; decode it first. */
    private func machine(namedOrPath text: String) -> URL? {
        let decoded = text.contains("+") ? text.replacingOccurrences(of: "+", with: " ") : text
        if let folder = machineFolder(for: decoded) { return folder }
        for u in urls where u.lastPathComponent == decoded { return u }
        for u in urls where u.deletingPathExtension().lastPathComponent == decoded { return u }
        if decoded.contains("%") {
            if let percentDecoded = decoded.removingPercentEncoding, percentDecoded != decoded,
               let folder = machine(namedOrPath: percentDecoded) { return folder }
        }
        return nil
    }

    /// The PID of the running engine process, or nil if no machine is running.
    private func enginePID() -> pid_t? {
        lock.lock()
        defer { lock.unlock() }
        return process?.processIdentifier
    }

    /// Send a signal to the running engine process. Silent: callers turn false into their own
    /// message/alert (URL handler) or Apple-event reply. Returns false if no machine is running.
    @discardableResult
    private func signalEngine(_ sig: Int32) -> Bool {
        guard let pid = enginePID() else { return false }
        return kill(pid, sig) == 0
    }

    /* Stop the running engine (SIGTERM) and restart the same machine when it exits.
     * The work() completion handler sees restartPending and re-runs run(folder). */
    @discardableResult
    private func restartMachine(_ folder: URL) -> Bool {
        guard signalEngine(SIGTERM) else { return false }
        lock.lock()
        restartPending = folder
        lock.unlock()
        return true
    }

    private func openMachine(_ url: URL, reportErrors: Bool = true) -> Bool {
        guard !busy else {
            if reportErrors { show(InstallError("Another machine is running.")) }
            return false
        }
        do { let _ = try Installation.load(url) } catch {
            if reportErrors { show(error) }
            return false
        }
        if let i = urls.firstIndex(of: url) { index = i }
        message = ""
        work {
            try self.resources.validate()
            try self.run(url)
        }
        return true
    }

    /* Apple events (AppleScript `tell application "Ptolemy" to …`).
     *
     * NSAppleEventDescriptor facts this code relies on:
     * - An event has a class + ID, each a FourCharCode: exactly 4 bytes packed big-endian
     *   ('PtOm'/'PtOp'…). NSAppleEventManager matches handlers by that pair, so registration
     *   codes and the sdef codes must be the same 4 chars; longer strings here collapsed to 0.
     * - The direct object is the parameter with keyword keyDirectObject ('----'): what
     *   AppleScript passes after `to` (a file, text, a list…). Named sdef parameters arrive
     *   under their own codes ('PtMc' = machine, 'PtGn' = guest name, 'PtHd' = host directory).
     * - A `file` direct parameter does not arrive as a POSIX path string: modern AppleScript
     *   sends a file URL ('furl', stringValue "file:///…"), older sends an alias whose
     *   stringValue is an HFS colon path. decodeDescriptor() handles both shapes we can use.
     * - The result goes back by setting keyDirectObject on the reply event passed to the
     *   handler; nothing is sent after the handler returns, so replies are built synchronously. */

    private func aeCode(_ s: String) -> UInt32 {
        let bytes = [UInt8](s.utf8)
        guard bytes.count == 4 else { return 0 }
        return UInt32(bytes[0]) << 24 | UInt32(bytes[1]) << 16 | UInt32(bytes[2]) << 8 | UInt32(bytes[3])
    }

    private let aeClass: UInt32 = 0x50744f6d // 'PtOm'

    private func registerAppleEventHandlers() {
        let manager = NSAppleEventManager.shared()
        let ec = aeClass
        manager.setEventHandler(self, andSelector: #selector(handleOpen(_:_:)), forEventClass: ec, andEventID: aeCode("PtOp"))
        manager.setEventHandler(self, andSelector: #selector(handlePause(_:_:)), forEventClass: ec, andEventID: aeCode("PtPa"))
        manager.setEventHandler(self, andSelector: #selector(handleResume(_:_:)), forEventClass: ec, andEventID: aeCode("PtRe"))
        manager.setEventHandler(self, andSelector: #selector(handleShutDown(_:_:)), forEventClass: ec, andEventID: aeCode("PtSh"))
        manager.setEventHandler(self, andSelector: #selector(handleStop(_:_:)), forEventClass: ec, andEventID: aeCode("PtSt"))
        manager.setEventHandler(self, andSelector: #selector(handleRestart(_:_:)), forEventClass: ec, andEventID: aeCode("PtRs"))
        manager.setEventHandler(self, andSelector: #selector(handleAgentStatus(_:_:)), forEventClass: ec, andEventID: aeCode("PtAs"))
        manager.setEventHandler(self, andSelector: #selector(handleAgentCommand(_:_:)), forEventClass: ec, andEventID: aeCode("PtAc"))
        manager.setEventHandler(self, andSelector: #selector(handleSendFile(_:_:)), forEventClass: ec, andEventID: aeCode("PtSe"))
        manager.setEventHandler(self, andSelector: #selector(handleGetFile(_:_:)), forEventClass: ec, andEventID: aeCode("PtGe"))
        manager.setEventHandler(self, andSelector: #selector(handleClipboard(_:_:)), forEventClass: ec, andEventID: aeCode("PtCl"))
        manager.setEventHandler(self, andSelector: #selector(handleMachineInfo(_:_:)), forEventClass: ec, andEventID: aeCode("PtMi"))
        manager.setEventHandler(self, andSelector: #selector(handleGetToken(_:_:)), forEventClass: ec, andEventID: aeCode("PtTk"))
        /* Standard events: 'aevt'/'odoc' (open documents; Finder/AppleScript `open`) and 'aevt'/'quit'. */
        let aevt = aeCode("aevt")
        manager.setEventHandler(self, andSelector: #selector(handleStdOpen(_:_:)), forEventClass: aevt, andEventID: aeCode("odoc"))
        manager.setEventHandler(self, andSelector: #selector(handleStdQuit(_:_:)), forEventClass: aevt, andEventID: aeCode("quit"))
    }

    /* One descriptor as usable text: file URLs become POSIX paths; plain text passes through. */
    private func decodeDescriptor(_ d: NSAppleEventDescriptor) -> String? {
        func fourChar(_ v: UInt32) -> String {
            String([v >> 24, v >> 16, v >> 8, v].map { UInt8($0 & 0xff) }.map { $0 >= 32 && $0 < 127 ? Character(UnicodeScalar($0)) : Character("?") })
        }
        if let s = d.stringValue {
            if s.contains(":"), !s.hasPrefix("/") { NSLog("PtolemyAE type=%@ value=%@", fourChar(d.descriptorType), s) }
            if s.hasPrefix("file://") { return URL(string: s)?.path }
            /* File-ish descriptors ('alis' alias, 'fsrf' FSRef) carry an HFS colon path "Volume:dir:…:file"
             * as stringValue; the volume name is not a path component. Coercing to a file URL ('furl')
             * asks the AE manager to resolve it properly; fall back to manual colon conversion. */
            let t = d.descriptorType
            if t == aeCode("alis") || t == aeCode("fsrf") || t == aeCode("furl") {
                if let coerced = d.coerce(toDescriptorType: aeCode("furl")), let cs = coerced.stringValue, cs.hasPrefix("file://") {
                    return URL(string: cs)?.path
                }
                if s.contains(":"), !s.hasPrefix("/") {
                    let parts = s.split(separator: ":", omittingEmptySubsequences: false)
                    if parts.count > 1 { return "/" + parts.dropFirst().joined(separator: "/") }
                }
            }
            return s
        }
        if let coerced = d.coerce(toDescriptorType: aeCode("furl")), let s = coerced.stringValue {
            return URL(string: s)?.path ?? s
        }
        return nil
    }

    /* The direct object ('----') as text, or nil. A list direct object is not text; see directParamList. */
    private func directParamString(_ coreEvent: NSAppleEventDescriptor) -> String? {
        coreEvent.paramDescriptor(forKeyword: keyDirectObject).flatMap(decodeDescriptor)
    }

    /* The direct object as a list of strings (agent command argv, or an 'odoc' file list). */
    private func directParamList(_ coreEvent: NSAppleEventDescriptor) -> [String]? {
        guard let d = coreEvent.paramDescriptor(forKeyword: keyDirectObject),
              d.descriptorType == aeCode("list"), d.numberOfItems > 0 else { return nil }
        var out = [String]()
        for i in 1...d.numberOfItems {
            if let item = d.atIndex(i), let s = decodeDescriptor(item) { out.append(s) }
        }
        return out.isEmpty ? nil : out
    }

    /* A named sdef parameter (e.g. "PtMc") as text. */
    private func paramString(_ coreEvent: NSAppleEventDescriptor, _ code: String) -> String? {
        coreEvent.paramDescriptor(forKeyword: aeCode(code)).flatMap(decodeDescriptor)
    }

    /* The machine an event refers to: the named `machine` parameter when present, else (only
     * where the direct object is not already the payload) the direct object, else nil = running/selected.
     * Returns nil folder with specified=true when a named machine does not resolve. */
    private func eventMachine(_ coreEvent: NSAppleEventDescriptor, directIsMachine: Bool) -> (folder: URL?, specified: Bool) {
        let text = paramString(coreEvent, "PtMc") ?? (directIsMachine ? directParamString(coreEvent) : nil)
        guard let text = text, !text.isEmpty else { return (nil, false) }
        return (machine(namedOrPath: text), true)
    }

    private func noSuchMachine(_ coreEvent: NSAppleEventDescriptor, directIsMachine: Bool) -> String? {
        let (folder, specified) = eventMachine(coreEvent, directIsMachine: directIsMachine)
        if specified, folder == nil {
            let text = paramString(coreEvent, "PtMc") ?? directParamString(coreEvent) ?? ""
            return "Error: No such .ptolemy machine: \(text)"
        }
        return nil
    }

    /* The security token file: <library root>/security-token (0600). */
    private var tokenURL: URL {
        library.root.appendingPathComponent(tokenFileName)
    }

    /* 128-bit token as 32 hex chars (16 random bytes; SystemRandomNumberGenerator is arc4random-backed). */
    private func randomToken() -> String {
        (0..<16).map { _ in String(format: "%02x", UInt8.random(in: 0...255)) }.joined()
    }

    /* Load the stored security token, or generate and store a new one. Existing tokens keep working. */
    private func loadSecurityToken() -> String {
        if let existing = try? String(contentsOf: tokenURL, encoding: .utf8) {
            let trimmed = existing.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmed.isEmpty { return trimmed }
        }
        let newToken = randomToken()
        try? newToken.write(to: tokenURL, atomically: true, encoding: .utf8)
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: tokenURL.path)
        return newToken
    }

    /* Whether the user has chosen to expose the token via AppleScript. */
    private func loadExposeTokenPref() -> Bool {
        UserDefaults.standard.bool(forKey: "PtolemyExposeTokenViaAppleScript")
    }

    /* Save the expose-token preference. */
    private func saveExposeTokenPref(_ value: Bool) {
        UserDefaults.standard.set(value, forKey: "PtolemyExposeTokenViaAppleScript")
    }

    /* Generate a new random token, store it, and return it. */
    private func generateNewToken() -> String {
        let newToken = randomToken()
        securityToken = newToken
        try? newToken.write(to: tokenURL, atomically: true, encoding: .utf8)
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: tokenURL.path)
        return newToken
    }

    /* Validate a ptolemy:// URL's ?token= against the stored token. Fail closed: no token, no access.
     * (URLs are deferred until after launch, so the token is loaded by the time this runs.) */
    private func validateToken(_ url: URL) -> Bool {
        if securityToken == nil, library != nil { securityToken = loadSecurityToken() }
        guard let token = securityToken,
              let components = URLComponents(url: url, resolvingAgainstBaseURL: false),
              let provided = components.queryItems?.first(where: { $0.name == "token" })?.value else {
            return false
        }
        return provided == token
    }

    /* Send a text reply back to the AppleScript caller: the result is the reply's direct object. */
    private func sendReply(_ replyEvent: NSAppleEventDescriptor, _ text: String) {
        replyEvent.setParam(NSAppleEventDescriptor(string: text), forKeyword: keyDirectObject)
    }

    /* Open a .ptolemy machine folder and run its VM. Direct object: folder (file or path text) or a machine name. */
    @objc private func handleOpen(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        let (folder, specified) = eventMachine(coreEvent, directIsMachine: true)
        let target = folder ?? (specified ? nil : selected)
        guard let target = target else {
            if let text = directParamString(coreEvent), !text.isEmpty {
                sendReply(replyEvent, "Error: No such .ptolemy machine: \(text)")
            } else {
                sendReply(replyEvent, "Error: missing .ptolemy folder parameter")
            }
            return
        }
        sendReply(replyEvent, coreOpen(target, reportErrors: false))
    }

    @objc private func handlePause(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreSignal(SIGUSR1, "Pause", specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    @objc private func handleResume(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreSignal(SIGUSR2, "Resume", specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    @objc private func handleShutDown(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreSignal(SIGHUP, "Shut down", specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    @objc private func handleStop(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreSignal(SIGTERM, "Stop", specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    @objc private func handleRestart(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        let specified = eventMachine(coreEvent, directIsMachine: true).folder
        let target = specified ?? running ?? selected
        guard let folder = target else { sendReply(replyEvent, "Error: no machine specified"); return }
        sendReply(replyEvent, coreRestart(folder, specifiedFolder: specified))
    }

    @objc private func handleAgentStatus(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreAgentStatus(specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    /* Run a command in the guest. Direct object: command argv as a list, or space-split text. */
    @objc private func handleAgentCommand(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: false) { sendReply(replyEvent, err); return }
        let argv = directParamList(coreEvent)
            ?? directParamString(coreEvent)?.split(separator: " ", omittingEmptySubsequences: true).map(String.init)
        guard let argv = argv, !argv.isEmpty else { sendReply(replyEvent, "Error: missing command text"); return }
        sendReply(replyEvent, coreAgentCommand(argv, timeout: 10,
                                               specifiedFolder: eventMachine(coreEvent, directIsMachine: false).folder))
    }

    /* Send a host file or folder into the guest (folders tarred on the Mac, untarred on the guest Desktop).
     * Direct object: host path (file URL from `POSIX file`, else path text). Named: guest name, machine. */
    @objc private func handleSendFile(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: false) { sendReply(replyEvent, err); return }
        guard let hostPath = directParamString(coreEvent), !hostPath.isEmpty else {
            sendReply(replyEvent, "Error: missing host file path"); return
        }
        sendReply(replyEvent, coreSend(hostPath: hostPath, guestName: paramString(coreEvent, "PtGn"),
                                       timeout: 60,
                                       specifiedFolder: eventMachine(coreEvent, directIsMachine: false).folder))
    }

    /* Get a guest file or folder to the host (folders tarred in the guest, untarred here).
     * Direct object: absolute guest path. Named: host directory, machine. */
    @objc private func handleGetFile(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: false) { sendReply(replyEvent, err); return }
        guard let guestPath = directParamString(coreEvent), !guestPath.isEmpty else {
            sendReply(replyEvent, "Error: missing guest file path"); return
        }
        sendReply(replyEvent, coreGet(guestPath: guestPath, hostDirectory: paramString(coreEvent, "PtHd"),
                                      timeout: 60,
                                      specifiedFolder: eventMachine(coreEvent, directIsMachine: false).folder))
    }

    /* Set the guest pasteboard text. Direct object: the text. Named: machine. */
    @objc private func handleClipboard(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: false) { sendReply(replyEvent, err); return }
        guard let text = directParamString(coreEvent) else { sendReply(replyEvent, "Error: missing text"); return }
        sendReply(replyEvent, coreClipboard(text, timeout: 10,
                                            specifiedFolder: eventMachine(coreEvent, directIsMachine: false).folder))
    }

    /* Get guest system info as JSON. */
    @objc private func handleMachineInfo(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        if let err = noSuchMachine(coreEvent, directIsMachine: true) { sendReply(replyEvent, err); return }
        sendReply(replyEvent, coreMachineInfo(specifiedFolder: eventMachine(coreEvent, directIsMachine: true).folder))
    }

    /* Get the security token for ptolemy:// URI access. Only when "Expose token via AppleScript" is on. */
    @objc private func handleGetToken(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard exposeTokenViaAppleScript else {
            sendReply(replyEvent, "Error: token exposure via AppleScript is disabled. Enable it in Settings…")
            return
        }
        guard let token = securityToken else {
            sendReply(replyEvent, "Error: no security token available.")
            return
        }
        sendReply(replyEvent, token)
    }

    /* Standard 'aevt'/'odoc': open documents (Finder double-click goes through apply(_:openFile:) instead;
     * AppleScript `open` arrives here, direct object a file URL or a list of them). */
    @objc private func handleStdOpen(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        let texts = directParamList(coreEvent) ?? directParamString(coreEvent).map { [$0] } ?? []
        guard let text = texts.first, let folder = machine(namedOrPath: text) ?? (text.hasPrefix("/") ? URL(fileURLWithPath: text) : nil),
              folder.pathExtension == "ptolemy" else {
            sendReply(replyEvent, "Error: missing .ptolemy folder parameter")
            return
        }
        sendReply(replyEvent, coreOpen(folder, reportErrors: false))
    }

    /* Standard 'aevt'/'quit': AppleScript `quit` stops the engine. */
    @objc private func handleStdQuit(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        sendReply(replyEvent, signalEngine(SIGTERM) ? "Quit sent" : "Error: No machine is running.")
    }

    static func main() {
        let app = NSApplication.shared
        let delegate = PtolemyApp()
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }
}
private func directoryExists(_ url: URL) -> Bool {
    var folder: ObjCBool = false
    return FileManager.default.fileExists(atPath: url.path, isDirectory: &folder) && folder.boolValue
}
