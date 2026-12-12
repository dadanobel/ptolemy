// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit
import UniformTypeIdentifiers

/* The machines are always listed; the selected one has one large button whose words say what it does now (Start Tiger, Show Tiger's Window,
 * Continue Installation, Finish Setup); a new machine is made in its own sheet. The window, its look and the sheets: Launcher.swift. */
final class PtolemyApp: NSObject, NSApplicationDelegate, NSWindowDelegate, NSDraggingDestination, NSUserInterfaceValidations {
    private var window: NSWindow!, library: ProductLibrary!, ui: MainWindow!, form: NewMachineForm?
    private var urls = [URL](), items = [Installation?](), index = 0, installer: URL?, identity: InstallerIdentity?,
        message = ""
    private var busy = false, quitting = false, running: URL?, started: Date?, pendingOpen: URL?, restartPending: URL?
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
        do { library = try ProductLibrary() } catch {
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
        NSApp.mainMenu = mainMenu(target: self)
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
        if let url = pendingOpen { pendingOpen = nil; _ = openMachine(url) }
        registerAppleEventHandlers()
    }
    private func reload() {
        do {
            urls = try library.list()
            items = urls.map { try? Installation.load($0) }
        } catch { show(error) }
        if !urls.indices.contains(index) { index = max(0, urls.count - 1) }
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
                "PowerPC \(cpu) · \(item.ram >= 1024 && item.ram % 1024 == 0 ? "\(item.ram / 1024) GB" : "\(item.ram) MB") memory · \(item.diskGiB) GB disk"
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
            m.specs = "Drop a Tiger or Leopard install DVD image onto this window, or choose New Machine…"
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
        case #selector(reveal): return selected != nil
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
    @objc func aboutWeb() {
        let a = NSAlert()
        a.messageText = "Web pages in Tiger and Leopard"
        a.informativeText =
            "The browsers of Tiger and Leopard can no longer open most of today’s secure sites. To help them, your Mac fetches http:// pages for them over a secure HTTPS connection whenever the site offers one, and adjusts them a little (links, newer picture formats) so the old browsers can show them. All of this happens on this Mac and nothing is sent anywhere else: the sites are reached the same way as when you browse on your Mac. Browsers that handle https:// themselves, such as PowerFox, connect directly."
        a.beginSheetModal(for: window)
    }
    @objc func reveal() { if let f = selected { NSWorkspace.shared.activateFileViewerSelecting([f]) } }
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
        p.title = "Choose a PowerPC Tiger or Leopard Install DVD Image"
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
                let image = try ImageMount(image: url, readOnly: true)
                let identity = try validateSystemVolume(image.volume)
                try image.close()
                DispatchQueue.main.async {
                    self.installer = url
                    self.identity = identity
                    guard let f = self.form else { return }
                    if ["Tiger", "Leopard"].contains(f.name.stringValue) { f.name.stringValue = identity.system }
                    f.chosen.stringValue = "\(Art.fullName(identity)) (\(identity.build)) for PowerPC · \(url.lastPathComponent)"
                }
            } catch {
                DispatchQueue.main.async {
                    self.form?.chosen.stringValue = "Not a PowerPC Tiger or Leopard install DVD: \(error)"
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
        item.diskGiB = Int(f.slider.doubleValue)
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
            if item.phase == .toolsPending {
                state("Installing Ptolemy Tools…")
                let medium = try ImageMount(image: resources.tools, readOnly: true)
                do {
                    let target = try ImageMount(
                        image: folder.appendingPathComponent("Tiger.sparsebundle"), readOnly: false)
                    try ToolsPreinstaller.install(volume: target.volume, medium: medium.volume)
                    item.systemIdentity = try? validateSystemVolume(target.volume, installer: false)
                    item.toolsDigest = try? resources.toolsDigest()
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
            if item.phase == .installer {
                state("Opening the \(item.installerIdentity.system) installer…")
                optical = try openInstaller(item, shadow: shadow)
                _ = try validateSystemVolume(optical!.volume)
            }
            try ImageMount.requireDetached(folder.appendingPathComponent("Tiger.sparsebundle"))
            /* Silent Tools update (owner, 17.11): a machine whose disk has other Tools than this Ptolemy carries gets them
             * before it starts - the files on the disk now, the guest's own install at the next login, with no question. A
             * failure only leaves the earlier Tools: the machine starts anyway. Before ensureBundleV1: a writable attach. */
            if item.phase == .ready, item.toolsDigest != (try? resources.toolsDigest()) {
                state("Updating Ptolemy Tools…")
                do {
                    _ = try updateTools(folder, &item, resources)
                    state("")
                } catch {
                    state("Ptolemy Tools were not updated (\(error)); \(item.installerIdentity.system) starts with the Tools it has.")
                }
            }
            if item.phase == .ready, try ensureBundleV1(folder.appendingPathComponent("Tiger.sparsebundle")) {
                state("The disk had been opened in Finder; Ptolemy converted it back.")
            }
            let child = Process()
            child.executableURL = resources.engine
            child.arguments = resources.arguments(
                item, folder, cd: optical.map { $0.device.replacingOccurrences(of: "/dev/disk", with: "/dev/rdisk") })
            child.environment = resources.environment(item.phase, item)
            child.environment?["PT_GUEST_SYSTEM"] = item.installerIdentity.system  // the engine's menus and messages name it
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
            let (alert, cpu, ram, disk, display, upscale, scale, exposeToken, generateToken, tokenField) =
                settingsAlert(item)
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
                item.ram = Int(ram.titleOfSelectedItem!)!
                item.display = display.indexOfSelectedItem > 0 ? displayModes[display.indexOfSelectedItem] : nil
                item.upscale = upscale.state == .on
                let chosen = renderScales[scale.indexOfSelectedItem]
                item.renderScale = chosen == defaultRenderScale ? nil : chosen  // nil follows the default
                guard let size = Int(disk.stringValue), size >= item.diskGiB && size <= 120 else {
                    self.show(InstallError("Disk size must stay the same or increase, up to 120 GB"))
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

    /* A ptolemy:// URL controls a machine:
     *   ptolemy://open?path=/path/to/machine.ptolemy            start the VM
     *   ptolemy://pause?path=/path/to/machine.ptolemy           pause (SIGUSR1)
     *   ptolemy://resume?path=/path/to/machine.ptolemy          resume (SIGUSR2)
     *   ptolemy://shut-down?path=/path/to/machine.ptolemy       graceful guest shutdown (SIGHUP)
     *   ptolemy://stop?path=/path/to/machine.ptolemy            stop the engine (SIGTERM)
     *   ptolemy://restart?path=/path/to/machine.ptolemy         stop and restart the VM
     * Agent control (needs Ptolemy Agent enabled inside the guest OS):
     *   ptolemy://agent?path=...&op=status                      is the agent registered?
     *   ptolemy://agent?path=...&op=command&argv=/bin/ls&argv=/ run a command in the guest
     *   ptolemy://send?path=...&host=/host/file&guest=name      send a host file into the guest
     *   ptolemy://get?path=...&guest=/guest/file&host=/dir      get a guest file to the host
     *   ptolemy://clipboard?path=...&text=hello                 set the guest pasteboard
     *   ptolemy://machine?path=...                              guest sysctl as JSON
     * The action may be the URL host (ptolemy://pause?path=…) or ?action=….
     * Eject CD and fullscreen toggle are engine UI controls and are not available from outside.
     */
    func application(_ app: NSApplication, open urls: [URL]) {
        for url in urls where url.scheme == "ptolemy" {
            /* Option D security gate: every ptolemy:// URL must carry ?token=<security token>.
             * This prevents random web pages or apps from sending URI commands to the VM. */
            guard validateToken(url) else {
                show(InstallError("Rejected ptolemy:// URL: missing or invalid security token."))
                continue
            }
            let components = URLComponents(url: url, resolvingAgainstBaseURL: false)
            let action = url.host ?? components?.queryItems?.first(where: { $0.name == "action" })?.value ?? "open"
            guard let pathItem = components?.queryItems?.first(where: { $0.name == "path" }),
                  let path = pathItem.value, !path.isEmpty else {
                show(InstallError("Invalid ptolemy:// URL: \(url.absoluteString)"))
                continue
            }
            guard let folder = machineFolder(for: path) else {
                show(InstallError("No such .ptolemy machine: \(path)"))
                continue
            }
            /* Same defer-to-launch logic as openFile. */
            guard window != nil else {
                pendingOpen = folder
                continue
            }
            switch action {
            case "open":
                _ = openMachine(folder)
            case "pause":
                _ = signalEngine(SIGUSR1)
            case "resume":
                _ = signalEngine(SIGUSR2)
            case "shut-down":
                _ = signalEngine(SIGHUP)
            case "stop":
                _ = signalEngine(SIGTERM)
            case "restart":
                restartMachine(folder)
            case "agent":
                handleAgent(folder, components: components)
            case "send":
                handleSend(folder, components: components)
            case "get":
                handleGet(folder, components: components)
            case "clipboard":
                handleClipboard(folder, components: components)
            case "machine":
                handleMachine(folder)
            case "eject-cd", "fullscreen-on", "fullscreen-off":
                show(InstallError("\(action) is an engine UI control and is not available from outside Ptolemy."))
            default:
                show(InstallError("Unknown ptolemy:// action: \(action)"))
            }
        }
    }

    /* The engine's agent socket: ~/.ptolemy-agent/window.<enginePID>. Only valid while a machine runs. */
    private func agentSocketPath() -> String? {
        guard let pid = enginePID() else { return nil }
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        return home + "/.ptolemy-agent/window.\(pid)"
    }

    /* Agent protocol operations. The guest must be running with Ptolemy Agent enabled. */
    private func handleAgent(_ folder: URL, components: URLComponents?) {
        let op = components?.queryItems?.first(where: { $0.name == "op" })?.value ?? "status"
        guard let socketPath = agentSocketPath() else {
            show(InstallError("No machine is running; the agent socket does not exist yet."))
            return
        }
        let client = AgentClient(socketPath: socketPath)
        switch op {
        case "status":
            if let text = client.status() {
                message = text.trimmingCharacters(in: .whitespacesAndNewlines)
                updateCard()
            } else {
                show(InstallError("The guest agent is not responding (is Ptolemy Agent enabled inside Mac OS X?)."))
            }
        case "command":
            let argv = components?.queryItems?.filter { $0.name == "argv" }.map { $0.value ?? "" } ?? []
            guard !argv.isEmpty else {
                show(InstallError("agent?op=command needs at least one argv= parameter."))
                return
            }
            let timeout = Int(components?.queryItems?.first(where: { $0.name == "timeout" })?.value ?? "10") ?? 10
            guard let result = client.command(argv: argv, seconds: timeout) else {
                show(InstallError("The guest agent did not answer (is it enabled inside Mac OS X?)."))
                return
            }
            message = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
            if result.exitStatus != 0 {
                message += "\n[exit \(result.exitStatus)]"
            }
            updateCard()
        default:
            show(InstallError("Unknown agent op: \(op). Use status or command."))
        }
    }

    private func handleSend(_ folder: URL, components: URLComponents?) {
        guard let socketPath = agentSocketPath() else {
            show(InstallError("No machine is running; the agent socket does not exist yet."))
            return
        }
        guard let host = components?.queryItems?.first(where: { $0.name == "host" })?.value,
              !host.isEmpty else {
            show(InstallError("send needs a host= parameter (absolute host file path)."))
            return
        }
        let guest = components?.queryItems?.first(where: { $0.name == "guest" })?.value
            ?? (host as NSString).lastPathComponent
        let seconds = Int(components?.queryItems?.first(where: { $0.name == "timeout" })?.value ?? "60") ?? 60
        let client = AgentClient(socketPath: socketPath)
        if client.sendFile(hostPath: host, guestName: guest, seconds: seconds) {
            message = "Sent \(host) to the guest as \(guest)"
        } else {
            show(InstallError("Could not send the file (is the agent enabled inside Mac OS X?)."))
        }
        updateCard()
    }

    private func handleGet(_ folder: URL, components: URLComponents?) {
        guard let socketPath = agentSocketPath() else {
            show(InstallError("No machine is running; the agent socket does not exist yet."))
            return
        }
        guard let guest = components?.queryItems?.first(where: { $0.name == "guest" })?.value,
              !guest.isEmpty else {
            show(InstallError("get needs a guest= parameter (absolute guest file path)."))
            return
        }
        let hostDir = components?.queryItems?.first(where: { $0.name == "host" })?.value
            ?? FileManager.default.urls(for: .downloadsDirectory, in: .userDomainMask)[0].path
        let seconds = Int(components?.queryItems?.first(where: { $0.name == "timeout" })?.value ?? "60") ?? 60
        let client = AgentClient(socketPath: socketPath)
        if client.getFile(guestPath: guest, hostDirectory: hostDir, seconds: seconds) {
            message = "Received \(guest) into \(hostDir)"
        } else {
            show(InstallError("Could not receive the file (is the agent enabled inside Mac OS X?)."))
        }
        updateCard()
    }

    private func handleClipboard(_ folder: URL, components: URLComponents?) {
        guard let socketPath = agentSocketPath() else {
            show(InstallError("No machine is running; the agent socket does not exist yet."))
            return
        }
        guard let text = components?.queryItems?.first(where: { $0.name == "text" })?.value else {
            show(InstallError("clipboard needs a text= parameter."))
            return
        }
        let seconds = Int(components?.queryItems?.first(where: { $0.name == "timeout" })?.value ?? "10") ?? 10
        let client = AgentClient(socketPath: socketPath)
        if client.clipboard(text: text, seconds: seconds) {
            message = "Guest pasteboard set"
        } else {
            show(InstallError("Could not set the pasteboard (is the agent enabled inside Mac OS X?)."))
        }
        updateCard()
    }

    private func handleMachine(_ folder: URL) {
        guard let socketPath = agentSocketPath() else {
            show(InstallError("No machine is running; the agent socket does not exist yet."))
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let result = client.command(argv: ["/Ptolemy/machine"], seconds: 10) else {
            show(InstallError("The guest agent did not answer (is it enabled inside Mac OS X?)."))
            return
        }
        message = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
        updateCard()
    }

    /* Find a library machine folder for a path given in a ptolemy:// URL. */
    private func machineFolder(for path: String) -> URL? {
        let candidate = URL(fileURLWithPath: path)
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

    /* Resolve a machine for open/send/get operations from a ptolemy:// URL or Apple event.
     * Machine is specified by ?machine= query parameter, or falls back to the selected/running machine. */
    private func machineForOpenFile(_ url: URL) -> URL? {
        /* Try ?machine= query parameter first */
        let components = URLComponents(url: url, resolvingAgainstBaseURL: false)
        if let machineParam = components?.queryItems?.first(where: { $0.name == "machine" })?.value, !machineParam.isEmpty {
            if let folder = machineFolder(for: machineParam) { return folder }
            for u in urls where u.lastPathComponent == machineParam { return u }
            for u in urls where u.deletingPathExtension().lastPathComponent == machineParam { return u }
            return nil
        }
        /* Fall back to the selected/running machine */
        if let folder = selected { return folder }
        return nil
    }

    /* The agent socket for a specific machine folder. Falls back to the running machine's socket. */
    private func agentSocketPath(_ folder: URL) -> String? {
        guard let pid = enginePID() else { return nil }
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        return home + "/.ptolemy-agent/window.\(pid)"
    }

    /* Resolve a machine for open/send/get operations from a ptolemy:// URL or Apple event.
     * Machine is specified by ?machine= query parameter, or falls back to the selected/running machine. */
    private func machineForOpenFile(_ coreEvent: NSAppleEventDescriptor) -> URL? {
        /* Try ?machine= query parameter first */
        let directPath = coreEvent.paramDescriptor(forKeyword: keyDirectObject)?.stringValue ?? ""
        let url = URL(string: directPath) ?? URL(fileURLWithPath: "/")
        let components = URLComponents(url: url, resolvingAgainstBaseURL: false)
        if let machineParam = components?.queryItems?.first(where: { $0.name == "machine" })?.value, !machineParam.isEmpty {
            if let folder = machineFolder(for: machineParam) { return folder }
            for u in urls where u.lastPathComponent == machineParam { return u }
            for u in urls where u.deletingPathExtension().lastPathComponent == machineParam { return u }
            return nil
        }
        /* Fall back to the selected/running machine */
        if let folder = selected { return folder }
        return nil
    }

    /* The agent socket for the running machine. */
    private func agentSocketPathForFolder(_ folder: URL) -> String? {
        guard let pid = enginePID() else { return nil }
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        return home + "/.ptolemy-agent/window.\(pid)"
    }

    /// The PID of the running engine process, or nil if no machine is running.
    private func enginePID() -> pid_t? {
        lock.lock()
        defer { lock.unlock() }
        return process?.processIdentifier
    }

    /// Send a signal to the running engine process. Returns false if no machine is running.
    @discardableResult
    private func signalEngine(_ sig: Int32) -> Bool {
        guard let pid = enginePID() else {
            show(InstallError("No machine is running."))
            return false
        }
        guard kill(pid, sig) == 0 else {
            show(InstallError("Cannot signal the engine process."))
            return false
        }
        return true
    }

    /* Stop the running engine (SIGTERM) and restart the same machine when it exits.
     * The work() completion handler sees restartPending and re-runs run(folder). */
    private func restartMachine(_ folder: URL) {
        guard signalEngine(SIGTERM) else { return }
        lock.lock()
        restartPending = folder
        lock.unlock()
    }

    private func openMachine(_ url: URL) -> Bool {
        guard !busy else {
            show(InstallError("Another machine is running."))
            return false
        }
        do { let _ = try Installation.load(url) } catch {
            show(error)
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

    /* Convert a four-char code string (e.g. "Pto ") to its UInt32 value. */
    private func aeCode(_ s: String) -> UInt32 {
        let bytes = [UInt8](s.utf8)
        guard bytes.count == 4 else { return 0 }
        return UInt32(bytes[0]) << 24 | UInt32(bytes[1]) << 16 | UInt32(bytes[2]) << 8 | UInt32(bytes[3])
    }

    /* Apple events from AppleScript. The four-char codes match the sdef dictionary. */
    private func registerAppleEventHandlers() {
        let manager = NSAppleEventManager.shared()
        let ec = aeCode("PTOMSUIT")
        manager.setEventHandler(self, andSelector: #selector(handleOpen(_:_:)), forEventClass: ec, andEventID: aeCode("PTOPOPEN"))
        manager.setEventHandler(self, andSelector: #selector(handlePause(_:_:)), forEventClass: ec, andEventID: aeCode("PTOPAUSE"))
        manager.setEventHandler(self, andSelector: #selector(handleResume(_:_:)), forEventClass: ec, andEventID: aeCode("PTORESUM"))
        manager.setEventHandler(self, andSelector: #selector(handleShutDown(_:_:)), forEventClass: ec, andEventID: aeCode("PTOSHDWN"))
        manager.setEventHandler(self, andSelector: #selector(handleStop(_:_:)), forEventClass: ec, andEventID: aeCode("PTOSTOP"))
        manager.setEventHandler(self, andSelector: #selector(handleRestart(_:_:)), forEventClass: ec, andEventID: aeCode("PTORESTR"))
        manager.setEventHandler(self, andSelector: #selector(handleAgentStatus(_:_:)), forEventClass: ec, andEventID: aeCode("PTOAGTST"))
        manager.setEventHandler(self, andSelector: #selector(handleAgentCommand(_:_:)), forEventClass: ec, andEventID: aeCode("PTOAGTCM"))
        manager.setEventHandler(self, andSelector: #selector(handleSendFile(_:_:)), forEventClass: ec, andEventID: aeCode("PTOSENDF"))
        manager.setEventHandler(self, andSelector: #selector(handleGetFile(_:_:)), forEventClass: ec, andEventID: aeCode("PTOGETF"))
        manager.setEventHandler(self, andSelector: #selector(handleClipboard(_:_:)), forEventClass: ec, andEventID: aeCode("PTOCLIPB"))
        manager.setEventHandler(self, andSelector: #selector(handleMachineInfo(_:_:)), forEventClass: ec, andEventID: aeCode("PTOMACHN"))
        manager.setEventHandler(self, andSelector: #selector(handleGetToken(_:_:)), forEventClass: ec, andEventID: aeCode("PTOKENTK"))
        /* Also handle standard Apple events that AppleScript sends by default
         * (aevt = 'aevt', odoc = open document, quit = quit application). */
        let aevt = aeCode("aevt")
        manager.setEventHandler(self, andSelector: #selector(handleStdOpen(_:_:)), forEventClass: aevt, andEventID: aeCode("odoc"))
        manager.setEventHandler(self, andSelector: #selector(handleStdQuit(_:_:)), forEventClass: aevt, andEventID: aeCode("quit"))
    }

    /* Resolve a machine by name ("Tiger", "Leopard") or path. */
    private func machineByNameOrPath(_ text: String?) -> URL? {
        guard let text = text, !text.isEmpty else { return nil }
        if let candidate = URL(string: text), candidate.scheme == "file" {
            let path = candidate.path
            if let folder = machineFolder(for: path) { return folder }
        }
        if let folder = machineFolder(for: text) { return folder }
        for u in urls where u.lastPathComponent == text { return u }
        for u in urls where u.deletingPathExtension().lastPathComponent == text { return u }
        return nil
    }

    /* Extract the direct parameter from an Apple event as a string. */
    private func directParamString(_ coreEvent: NSAppleEventDescriptor) -> String? {
        guard let direct = coreEvent.paramDescriptor(forKeyword: keyDirectObject) else { return nil }
        return direct.stringValue
    }

    /* Extract the direct parameter as a file URL. Works when AppleScript passes a POSIX
     * path string (e.g. open "/path/to/machine.ptolemy"). HFS-style alias paths (colons)
     * are not supported; use ptolemy://open?path=... instead. */
    private func directParamURL(_ coreEvent: NSAppleEventDescriptor) -> URL? {
        guard let direct = coreEvent.paramDescriptor(forKeyword: keyDirectObject) else { return nil }
        if let path = direct.stringValue, !path.isEmpty, path.contains("/") {
            return URL(fileURLWithPath: path)
        }
        return nil
    }

    /* The security token file: Application Support/Ptolemy/security-token. */
    private var tokenURL: URL {
        library.root.appendingPathComponent(tokenFileName)
    }

    /* Load the stored security token, or generate a new 128-bit random one and store it. */
    private func loadSecurityToken() -> String {
        if let existing = try? String(contentsOf: tokenURL, encoding: .utf8), !existing.isEmpty {
            return existing
        }
        let hex = Array("0123456789abcdef")
        let newToken = (0..<16).map { _ in String(hex[Int.random(in: 0..<16)]) }.joined()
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

    /* Generate a new random 128-bit token, store it, and return it. */
    private func generateNewToken() -> String {
        let hex = Array("0123456789abcdef")
        let newToken = (0..<16).map { _ in String(hex[Int.random(in: 0..<16)]) }.joined()
        securityToken = newToken
        try? newToken.write(to: tokenURL, atomically: true, encoding: .utf8)
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: tokenURL.path)
        return newToken
    }

    /* Validate a ptolemy:// URL's ?token= parameter against the stored security token.
     * Returns true when the URL is allowed, false when it should be rejected. */
    private func validateToken(_ url: URL) -> Bool {
        guard let token = securityToken else { return true }
        guard let components = URLComponents(url: url, resolvingAgainstBaseURL: false),
              let provided = components.queryItems?.first(where: { $0.name == "token" })?.value else {
            return false
        }
        return provided == token
    }

    /* Send a text reply back to the AppleScript caller. */
    private func sendReply(_ replyEvent: NSAppleEventDescriptor, _ text: String) {
        replyEvent.setParam(NSAppleEventDescriptor(string: text), forKeyword: keyDirectObject)
    }

    /* Open a .ptolemy machine folder and run its VM. */
    @objc private func handleOpen(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = directParamURL(coreEvent) ?? (directParamString(coreEvent).flatMap { URL(fileURLWithPath: $0) }) else {
            sendReply(replyEvent, "Error: missing .ptolemy folder parameter")
            return
        }
        _ = openMachine(folder)
        sendReply(replyEvent, "Opened \(folder.lastPathComponent)")
    }

    /* Pause the running machine (SIGUSR1). */
    @objc private func handlePause(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        let target = machineByNameOrPath(directParamString(coreEvent))
        _ = target
        _ = signalEngine(SIGUSR1)
        sendReply(replyEvent, "Pause sent")
    }

    /* Resume a paused machine (SIGUSR2). */
    @objc private func handleResume(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        _ = machineByNameOrPath(directParamString(coreEvent))
        _ = signalEngine(SIGUSR2)
        sendReply(replyEvent, "Resume sent")
    }

    /* Gracefully shut down the guest system (SIGHUP). */
    @objc private func handleShutDown(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        _ = machineByNameOrPath(directParamString(coreEvent))
        _ = signalEngine(SIGHUP)
        sendReply(replyEvent, "Shut down sent")
    }

    /* Stop the emulator engine (SIGTERM). */
    @objc private func handleStop(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        _ = machineByNameOrPath(directParamString(coreEvent))
        _ = signalEngine(SIGTERM)
        sendReply(replyEvent, "Stop sent")
    }

    /* Stop and restart the machine. */
    @objc private func handleRestart(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        let target = machineByNameOrPath(directParamString(coreEvent)) ?? selected
        guard let folder = target else {
            sendReply(replyEvent, "Error: no machine specified")
            return
        }
        restartMachine(folder)
        sendReply(replyEvent, "Restarting \(folder.lastPathComponent)")
    }

    /* Check if the guest agent is registered. */
    @objc private func handleAgentStatus(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let socketPath = agentSocketPath() else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        if let text = client.status() {
            sendReply(replyEvent, text.trimmingCharacters(in: .whitespacesAndNewlines))
        } else {
            sendReply(replyEvent, "Agent not responding (is Ptolemy Agent enabled inside Mac OS X?)")
        }
    }

    /* Run a command inside the guest OS. Direct parameter is command text.
     * Machine is specified by ?machine= parameter or the currently running machine. */
    @objc private func handleAgentCommand(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = machineForOpenFile(coreEvent) else {
            sendReply(replyEvent, "Error: no machine specified")
            return
        }
        guard let socketPath = agentSocketPathForFolder(folder) else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let text = directParamString(coreEvent), !text.isEmpty else {
            sendReply(replyEvent, "Error: missing command text")
            return
        }
        let argv = text.split(separator: " ", omittingEmptySubsequences: true).map(String.init)
        guard let result = client.command(argv: argv, seconds: 10) else {
            sendReply(replyEvent, "Error: agent did not respond")
            return
        }
        var output = result.output.trimmingCharacters(in: .whitespacesAndNewlines)
        if result.exitStatus != 0 {
            output += "\n[exit \(result.exitStatus)]"
        }
        sendReply(replyEvent, output)
    }

    /* Send a host file into the guest. Direct parameter is the host file path.
     * Machine is specified by ?machine= parameter or the currently running machine.
     * Large files/directories are tarred in memory before transfer. */
    @objc private func handleSendFile(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = machineForOpenFile(coreEvent) else {
            sendReply(replyEvent, "Error: no machine specified")
            return
        }
        guard let socketPath = agentSocketPathForFolder(folder) else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let text = directParamString(coreEvent), !text.isEmpty else {
            sendReply(replyEvent, "Error: missing host file path")
            return
        }
        let hostURL = URL(fileURLWithPath: text)
        let guestName = hostURL.lastPathComponent
        if client.sendFile(hostPath: hostURL.path, guestName: guestName, seconds: 60) {
            sendReply(replyEvent, "Sent \(hostURL.lastPathComponent) to the guest")
        } else {
            sendReply(replyEvent, "Error: could not send file")
        }
    }

    /* Get a file from the guest. Direct parameter is the guest path.
     * Machine is specified by ?machine= parameter or the currently running machine. */
    @objc private func handleGetFile(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = machineForOpenFile(coreEvent) else {
            sendReply(replyEvent, "Error: no machine specified")
            return
        }
        guard let socketPath = agentSocketPathForFolder(folder) else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let guestPath = directParamString(coreEvent), !guestPath.isEmpty else {
            sendReply(replyEvent, "Error: missing guest file path")
            return
        }
        let hostDir = FileManager.default.urls(for: .downloadsDirectory, in: .userDomainMask)[0].path
        if client.getFile(guestPath: guestPath, hostDirectory: hostDir, seconds: 60) {
            sendReply(replyEvent, "Received \(guestPath) into \(hostDir)")
        } else {
            sendReply(replyEvent, "Error: could not receive file")
        }
    }

    /* Set the guest pasteboard text. Direct parameter is the text.
     * Machine is specified by ?machine= parameter or the currently running machine. */
    @objc private func handleClipboard(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = machineForOpenFile(coreEvent) else {
            sendReply(replyEvent, "Error: no machine specified")
            return
        }
        guard let socketPath = agentSocketPathForFolder(folder) else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let text = directParamString(coreEvent), !text.isEmpty else {
            sendReply(replyEvent, "Error: missing text")
            return
        }
        if client.clipboard(text: text, seconds: 10) {
            sendReply(replyEvent, "Pasteboard set")
        } else {
            sendReply(replyEvent, "Error: could not set pasteboard")
        }
    }

    /* Get guest system info as JSON. */
    @objc private func handleMachineInfo(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let socketPath = agentSocketPath() else {
            sendReply(replyEvent, "No machine running; agent socket not available")
            return
        }
        let client = AgentClient(socketPath: socketPath)
        guard let result = client.command(argv: ["/Ptolemy/machine"], seconds: 10) else {
            sendReply(replyEvent, "Error: agent did not respond")
            return
        }
        sendReply(replyEvent, result.output.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    /* Get the security token for ptolemy:// URI access. Only available when
     * exposeTokenViaAppleScript is on (prefs item "Expose token via AppleScript"). */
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

    /* Standard Apple event: open document (aevt/odoc). AppleScript sends this for "open". */
    @objc private func handleStdOpen(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        guard let folder = directParamURL(coreEvent) ?? (directParamString(coreEvent).flatMap { URL(fileURLWithPath: $0) }) else {
            sendReply(replyEvent, "Error: missing .ptolemy folder parameter")
            return
        }
        guard openMachine(folder) else {
            sendReply(replyEvent, "Error: could not open \(folder.lastPathComponent)")
            return
        }
        sendReply(replyEvent, "Opened \(folder.lastPathComponent)")
    }

    /* Standard Apple event: quit application (aevt/quit). AppleScript sends this for "quit". */
    @objc private func handleStdQuit(_ coreEvent: NSAppleEventDescriptor, _ replyEvent: NSAppleEventDescriptor) {
        _ = signalEngine(SIGTERM)
        sendReply(replyEvent, "Quit sent")
    }

    static func main() {
        let app = NSApplication.shared
        let delegate = PtolemyApp()
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }
}
