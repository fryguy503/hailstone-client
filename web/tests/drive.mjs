// Drives the browser build in headless Chromium (docs/web.md "Checking it").
import { spawn } from 'node:child_process';
import { mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { basename, join, dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

// ── CLI ────────────────────────────────────────────────────────────────────────
const argv = process.argv.slice(2);
function getArg(name) { const i = argv.indexOf('--' + name); return i !== -1 && i + 1 < argv.length ? argv[i + 1] : undefined; }
function getAllArgs(name) { return argv.flatMap((a, i) => a === '--' + name && i + 1 < argv.length ? [argv[i + 1]] : []); } // a value may start with --
function hasFlag(name) { return argv.includes('--' + name); }

const siteDir = resolve(getArg('site') ?? '.');
const gameDir = resolve(getArg('game') ?? '.');
const zone = getArg('zone'); // none: the login screen
const seconds = +(getArg('seconds') ?? 25);
const shotPath = getArg('shot');
const extraArgs = getAllArgs('arg');
const keys = getArg('keys') ?? '';
const steps = getAllArgs('do');
const pluginDirs = getAllArgs('plugin').map(d => resolve(d));
const chromiumBin = getArg('chromium') ?? '/usr/bin/chromium';
const useGpu = hasFlag('gpu');

// ── helpers ────────────────────────────────────────────────────────────────────
function freePort() {
    return new Promise(r => {
        const s = createServer();
        s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); });
    });
}

function sleep(ms) { return new Promise(r => setTimeout(r, ms)); }

// ── CDP client ─────────────────────────────────────────────────────────────────
class CDP {
    constructor(ws) { this.ws = ws; this.id = 0; this.pending = new Map(); this.handlers = new Map(); }
    static async connect(url) {
        const ws = new WebSocket(url);
        await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
        const cdp = new CDP(ws);
        ws.onmessage = e => {
            const msg = JSON.parse(e.data);
            if (msg.id !== undefined && cdp.pending.has(msg.id)) {
                const { resolve: res, reject: rej } = cdp.pending.get(msg.id);
                cdp.pending.delete(msg.id);
                msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
            } else if (msg.method) {
                for (const h of cdp.handlers.get(msg.method) ?? []) h(msg.params);
            }
        };
        return cdp;
    }
    send(method, params = {}) {
        const id = ++this.id;
        return new Promise((resolve, reject) => {
            this.pending.set(id, { resolve, reject });
            this.ws.send(JSON.stringify({ id, method, params }));
        });
    }
    on(method, handler) {
        if (!this.handlers.has(method)) this.handlers.set(method, []);
        this.handlers.get(method).push(handler);
    }
    close() { this.ws.close(); }
}

// ── main ───────────────────────────────────────────────────────────────────────
const errors = [];
const exceptions = [];
let serverProc, chromiumProc, tmpDir;
async function cleanUp() {
    const gone = chromiumProc && new Promise(r => chromiumProc.once('exit', r));
    chromiumProc?.kill();
    serverProc?.kill();
    await Promise.race([gone, sleep(3000)]); // it writes to its folder until then
    if (tmpDir) await rm(tmpDir, { recursive: true, force: true }).catch(() => {});
}
const watchdog = setTimeout(async () => {
    console.log(JSON.stringify({ ok: false, error: 'timed out', errors }));
    await cleanUp();
    process.exit(1);
}, (seconds + 45 + steps.reduce((sum, s) => sum + (+(s.match(/^(?:wait|fps|sound):(.*)/)?.[1] ?? 2)), 0)) * 1000);

try {
    // 1. Start HTTP server
    const port = +(getArg('gateway-port') ?? await freePort());
    const here = dirname(fileURLToPath(import.meta.url)), github = getArg('github');
    const gateway = github ? [join(here, 'local_github.py'), resolve(github)] : [join(here, '..', 'serve.py')];
    const launcher = getArg('launcher'); // the launcher's program: its page and folders in place of web/serve.py's
    let launcherAddress;
    const startGateway = () => {
        if (launcher) {
            serverProc = spawn(resolve(launcher), ['--no-browser', '--program', siteDir, '--data', resolve(getArg('data')), '--port', String(port),
                ...(hasFlag('verbose') ? ['--verbose'] : [])], { stdio: ['ignore', 'pipe', 2] });
            launcherAddress = new Promise(r => serverProc.stdout.once('data', text => r(String(text).trim())));
            return;
        }
        serverProc = spawn('python3', [...gateway, siteDir, '--port', String(port)], { stdio: ['ignore', github ? 2 : 'ignore', 'ignore'] });
    };
    startGateway();

    // Start Chromium
    tmpDir = await mkdtemp(join(tmpdir(), 'hailstone-'));
    const chromeArgs = [
        ...(hasFlag('window') ? [] : ['--headless=new']),
        '--remote-debugging-port=0',
        `--user-data-dir=${tmpDir}`,
        `--window-size=${getArg('size') ?? '1280,720'}`,
        '--no-first-run',
    ];
    if (hasFlag('window')) {
        // as a player starts it
    } else if (useGpu) {
        chromeArgs.push('--use-angle=vulkan', '--enable-gpu', '--ignore-gpu-blocklist');
    } else {
        chromeArgs.push('--use-angle=swiftshader', '--enable-unsafe-swiftshader');
    }
    chromiumProc = spawn(chromiumBin, chromeArgs, { stdio: 'ignore' });

    // Poll for DevToolsActivePort
    const portFile = join(tmpDir, 'DevToolsActivePort');
    let devtoolsPort;
    for (let i = 0; i < 150; i++) {
        try {
            const content = await readFile(portFile, 'utf8');
            const line = content.trim().split('\n')[0];
            if (line && /^\d+$/.test(line)) { devtoolsPort = +line; break; }
        } catch {}
        await sleep(100);
    }
    if (!devtoolsPort) throw new Error('Chromium did not write DevToolsActivePort within 15 s');

    // Wait for server to be ready
    await sleep(500);

    // 2. Open page via CDP
    const versionResp = await fetch(`http://127.0.0.1:${devtoolsPort}/json/version`);
    const { webSocketDebuggerUrl: browserWS } = await versionResp.json();
    const browserCDP = await CDP.connect(browserWS);

    const { targetId } = await browserCDP.send('Target.createTarget', { url: 'about:blank' });
    const { sessionId } = await browserCDP.send('Target.attachToTarget', { targetId, flatten: true });

    // Create a session-scoped CDP wrapper
    class SessionCDP {
        constructor(browserCDP, sessionId) { this.browserCDP = browserCDP; this.sessionId = sessionId; this.id = 0; this.pending = new Map(); this.handlers = new Map(); }
        send(method, params = {}) {
            const id = ++this.id;
            return new Promise((resolve, reject) => {
                this.pending.set(id, { resolve, reject });
                this.browserCDP.ws.send(JSON.stringify({ id, method, params, sessionId: this.sessionId }));
            });
        }
        on(method, handler) {
            if (!this.handlers.has(method)) this.handlers.set(method, []);
            this.handlers.get(method).push(handler);
        }
    }

    // Patch browser CDP to route session messages
    const origOnMessage = browserCDP.ws.onmessage;
    browserCDP.ws.onmessage = e => {
        const msg = JSON.parse(e.data);
        if (msg.id !== undefined && browserCDP.pending.has(msg.id)) {
            const { resolve: res, reject: rej } = browserCDP.pending.get(msg.id);
            browserCDP.pending.delete(msg.id);
            msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
        } else if (msg.sessionId) {
            // Route to session handlers — we need a session CDP instance
            // We'll handle this via the session's own pending map
            for (const [sid, sess] of sessions) {
                if (msg.sessionId === sid) {
                    if (msg.id !== undefined && sess.pending.has(msg.id)) {
                        const { resolve: res, reject: rej } = sess.pending.get(msg.id);
                        sess.pending.delete(msg.id);
                        msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
                    } else if (msg.method) {
                        for (const h of sess.handlers.get(msg.method) ?? []) h(msg.params);
                    }
                }
            }
        } else if (msg.method) {
            for (const h of browserCDP.handlers.get(msg.method) ?? []) h(msg.params);
        }
    };

    const sessions = new Map();
    const cdp = new SessionCDP(browserCDP, sessionId);
    sessions.set(sessionId, cdp);

    await cdp.send('Runtime.enable');
    await cdp.send('Page.enable');
    await cdp.send('DOM.enable');

    // Collect console messages and exceptions
    cdp.on('Runtime.consoleAPICalled', params => {
        const text = (params.args ?? []).map(a => a.value ?? a.description ?? '').join(' ');
        if (/error/i.test(text)) errors.push(text);
    });
    cdp.on('Runtime.exceptionThrown', params => {
        const desc = params.exceptionDetails?.exception?.description ?? params.exceptionDetails?.text ?? 'unknown';
        errors.push(desc);
        exceptions.push(desc);
    });

    // "Leave the page?" stays open for this long, then is agreed to
    const dialogSeconds = +(getArg('dialog') ?? 0);
    cdp.on('Page.javascriptDialogOpening', async () => {
        await sleep(dialogSeconds * 1000);
        await cdp.send('Page.handleJavaScriptDialog', { accept: true });
    });

    // Navigate to the page
    const url = new URL(`http://127.0.0.1:${getArg('through') ?? port}/`); // --through: a proxy of the test's own
    if (zone) url.searchParams.set('zone', zone);
    if (launcher) {
        await cdp.send('Page.navigate', { url: await launcherAddress }); // lets the browser in, and goes on to the page
        await sleep(1000);
    }
    if (!launcher || zone) await cdp.send('Page.navigate', { url: url.href });

    // Wait for page load
    await sleep(2000);

    await cdp.send('Runtime.evaluate', { expression: `window.hailstoneArgs = ${JSON.stringify(extraArgs)}` });

    // The browser's storage is the client's data folder, so a plugin's files go into its plugins/<name>/.
    for (const dir of pluginDirs) {
        for (const entry of await readdir(dir, { recursive: true, withFileTypes: true })) {
            if (!entry.isFile()) continue;
            const file = join(entry.parentPath, entry.name);
            const path = ['plugins', basename(dir), ...file.slice(dir.length + 1).split('/')];
            const { exceptionDetails } = await cdp.send('Runtime.evaluate', { awaitPromise: true, expression: `(async () => {
                const path = ${JSON.stringify(path)}, name = path.pop();
                let folder = await navigator.storage.getDirectory();
                for (const part of path) folder = await folder.getDirectoryHandle(part, { create: true });
                const out = await (await folder.getFileHandle(name, { create: true })).createWritable();
                await out.write(Uint8Array.from(atob('${(await readFile(file)).toString('base64')}'), c => c.charCodeAt(0)));
                await out.close();
            })()` });
            if (exceptionDetails) throw new Error(`${path.join('/')}: ${exceptionDetails.exception?.description}`);
        }
    }

    // 3. Pick the folder: through the file input, or (--handle) as Chromium's folder dialog would, with a handle that a
    // drop onto the page brings.
    const pressButton = async selector => {
        const { result } = await cdp.send('Runtime.evaluate', { returnByValue: true, expression:
            `(() => { const r = document.querySelector('${selector}').getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2, r.width]; })()` });
        const [x, y, width] = result.value;
        if (!width) throw new Error(selector + ' is not on the page');
        for (const type of ['mousePressed', 'mouseReleased'])
            await cdp.send('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1 });
    };
    const pickThroughInput = async () => {
        const { root } = await cdp.send('DOM.getDocument');
        const { nodeId } = await cdp.send('DOM.querySelector', { nodeId: root.nodeId, selector: '#folder' });
        if (nodeId) await cdp.send('DOM.setFileInputFiles', { files: [gameDir], nodeId });
    };
    if (launcher) {
        const { result, exceptionDetails } = await cdp.send('Runtime.evaluate', { awaitPromise: true, returnByValue: true, expression: `(async () => {
            if (${getArg('game') !== undefined}) { // else launcher.ini has it
                document.getElementById('path').value = ${JSON.stringify(gameDir)};
                document.getElementById('path-form').requestSubmit();
            }
            for (let i = 0; i < 100 && document.getElementById('play-btn').hidden && !document.getElementById('status').textContent; ++i) await new Promise(r => setTimeout(r, 50));
            return document.getElementById('status').textContent;
        })()` });
        if (exceptionDetails || result.value) throw new Error('the launcher: ' + (result.value ?? exceptionDetails.text));
        await pressButton('#play-btn');
    } else if (hasFlag('handle')) {
        await cdp.send('Runtime.evaluate', { expression: `
            addEventListener('dragover', e => e.preventDefault());
            addEventListener('drop', e => { e.preventDefault(); window.dropped = e.dataTransfer.items[0].getAsFileSystemHandle(); });
            window.showDirectoryPicker = () => window.dropped;` });
        const data = { items: [], files: [resolve(gameDir)], dragOperationsMask: 1 };
        for (const type of ['dragEnter', 'dragOver', 'drop'])
            await cdp.send('Input.dispatchDragEvent', { type, x: 100, y: 100, data });
        await sleep(200);
        await pressButton('#choose-btn');
    } else {
        await pickThroughInput();
    }

    // 4. Wait for frames
    let firstFrameSeconds = null;
    const startTime = Date.now();
    for (let i = 0; i < seconds * 10; i++) {
        const result = await cdp.send('Runtime.evaluate', { expression: 'window.hailstoneFrames || 0' });
        if (result.result.value > 0) { firstFrameSeconds = (Date.now() - startTime) / 1000; break; }
        await sleep(100);
    }

    // Measure FPS for 5 s
    let framesPerSecond = 0;
    let wasmMB = 0;
    if (firstFrameSeconds !== null) {
        const before = await cdp.send('Runtime.evaluate', { expression: 'window.hailstoneFrames || 0' });
        const t0 = Date.now();
        await sleep(5000);
        const after = await cdp.send('Runtime.evaluate', { expression: 'window.hailstoneFrames || 0' });
        framesPerSecond = (after.result.value - before.result.value) / ((Date.now() - t0) / 1000);

        const memResult = await cdp.send('Runtime.evaluate', {
            expression: 'window.hailstone?.wasmMemory?.buffer?.byteLength ?? 0'
        });
        wasmMB = (memResult.result.value / (1024 * 1024)).toFixed(2);
    }

    // 5. Key input
    if (keys) {
        for (const key of keys) {
            const code = `Key${key.toUpperCase()}`;
            const keyCode = key.toUpperCase().charCodeAt(0);
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyDown', code, key, windowsVirtualKeyCode: keyCode });
            await sleep(2000);
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyUp', code, key, windowsVirtualKeyCode: keyCode });
        }
    }

    // 6. Steps
    const stepRates = [];
    const sound = [];
    const evals = [];
    const shoot = async path => {
        const { data } = await cdp.send('Page.captureScreenshot', { format: 'png' });
        await writeFile(path, Buffer.from(data, 'base64'));
    };
    const keyCodes = { Enter: 13, Tab: 9, Escape: 27, Backspace: 8, ArrowUp: 38, ArrowDown: 40, ArrowLeft: 37, ArrowRight: 39 };
    for (const step of steps) {
        const colon = step.indexOf(':');
        const [what, value] = [step.slice(0, colon), step.slice(colon + 1)];
        if (what === 'wait') await sleep(+value * 1000);
        else if (what === 'shot') await shoot(value);
        else if (what === 'eval') evals.push((await cdp.send('Runtime.evaluate', { expression: value, awaitPromise: true, returnByValue: true, userGesture: true })).result.value);
        else if (what === 'trace') { // SECONDS,PATH: what Chromium's own processes do, for ui.perfetto.dev
            const [length, path] = value.split(',');
            const events = [];
            browserCDP.on('Tracing.dataCollected', ({ value: some }) => { for (const e of some) events.push(e); });
            const done = new Promise(resolve => browserCDP.on('Tracing.tracingComplete', resolve));
            await browserCDP.send('Tracing.start', { transferMode: 'ReportEvents',
                categories: 'gpu,gpu.angle,viz,cc,blink,toplevel,disabled-by-default-gpu.service' });
            await sleep(+length * 1000);
            await browserCDP.send('Tracing.end');
            await done;
            await writeFile(path, JSON.stringify({ traceEvents: events }));
        }
        else if (what === 'hide') { // SECONDS with another tab in front
            const other = await browserCDP.send('Target.createTarget', { url: 'about:blank' });
            await browserCDP.send('Target.activateTarget', { targetId: other.targetId });
            const state = async () => (await cdp.send('Runtime.evaluate', { returnByValue: true,
                expression: '[document.visibilityState, window.hailstoneFrames || 0]' })).result.value;
            const before = await state();
            await sleep(+value * 1000);
            const after = await state();
            evals.push({ hidden: before[0] + ' to ' + after[0], framesPerSecond: +((after[1] - before[1]) / +value).toFixed(1) });
            await browserCDP.send('Target.activateTarget', { targetId });
            await browserCDP.send('Target.closeTarget', { targetId: other.targetId });
        }
        else if (what === 'clipboard') { // puts TEXT there; without one, reads it into evals
            await browserCDP.send('Browser.grantPermissions', { permissions: ['clipboardReadWrite', 'clipboardSanitizedWrite'] });
            const expression = value ? `navigator.clipboard.writeText(${JSON.stringify(value)})` : 'navigator.clipboard.readText()';
            const { result } = await cdp.send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
            if (!value) evals.push(result.value ?? result.description);
        }
        else if (what === 'args') extraArgs.splice(0, extraArgs.length, ...value.split(' ')); // for the next reload
        else if (what === 'pick') await pickThroughInput();
        else if (what === 'button') await pressButton(value);
        else if (what === 'resize') { // WIDTH,HEIGHT of the page
            const [width, height] = value.split(',').map(Number);
            await cdp.send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
        } else if (what === 'reload') { // and the program's words again
            await cdp.send('Page.reload');
            await sleep(+value * 1000);
            await cdp.send('Runtime.evaluate', { expression: `window.hailstoneArgs = ${JSON.stringify(extraArgs)}` });
        }
        else if (what === 'gateway' && value === 'start') { // again, on the same port
            startGateway();
            await sleep(1000);
        }
        else if (what === 'gateway') serverProc.kill(value === 'stop' ? 'SIGKILL' : value); // the network goes
        else if (what === 'sound') { // the loudest sample SDL hands the browser (0 to 1), and whether it plays
            const { result } = await cdp.send('Runtime.evaluate', { awaitPromise: true, returnByValue: true, expression: `(async () => {
                const { audioContext, audio_playback } = window.hailstone.SDL3;
                const analyser = audioContext.createAnalyser();
                audio_playback.scriptProcessorNode.connect(analyser);
                const samples = new Float32Array(analyser.fftSize);
                let peak = 0;
                for (const end = Date.now() + ${+value * 1000}; Date.now() < end; await new Promise(r => setTimeout(r, 30))) {
                    analyser.getFloatTimeDomainData(samples);
                    for (const s of samples) peak = Math.max(peak, Math.abs(s));
                }
                return { state: audioContext.state, peak: +peak.toFixed(4) };
            })()` });
            sound.push(result.value ?? result.description);
        } else if (what === 'fps') {
            const count = async () => (await cdp.send('Runtime.evaluate', { expression: 'window.hailstoneFrames || 0' })).result.value;
            const [before, t0] = [await count(), Date.now()];
            await sleep(+value * 1000);
            stepRates.push(+((await count() - before) / ((Date.now() - t0) / 1000)).toFixed(1));
        }
        else if (what === 'click' || what === 'rclick') {
            const [x, y] = value.split(',').map(Number);
            const button = what === 'click' ? 'left' : 'right';
            await cdp.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y });
            await sleep(150); // a frame has to see the pointer there first
            await cdp.send('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button, clickCount: 1 });
            await sleep(100);
            await cdp.send('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button, clickCount: 1 });
            await sleep(150);
        } else if (what === 'drag') { // with the right button, which turns the camera
            const [x, y, toX, toY] = value.split(',').map(Number);
            await cdp.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y });
            await cdp.send('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'right', buttons: 2, clickCount: 1 });
            await sleep(200);
            for (let i = 1; i <= 20; i++) {
                await cdp.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x: x + (toX - x) * i / 20, y: y + (toY - y) * i / 20, button: 'right', buttons: 2 });
                await sleep(30);
            }
            await cdp.send('Input.dispatchMouseEvent', { type: 'mouseReleased', x: toX, y: toY, button: 'right', clickCount: 1 });
            await sleep(200);
        } else if (what === 'wheel') {
            await cdp.send('Input.dispatchMouseEvent', { type: 'mouseWheel', x: 640, y: 250, deltaX: 0, deltaY: +value });
            await sleep(300);
        } else if (what === 'text') {
            for (const c of value) {
                const code = /[a-z]/i.test(c) ? `Key${c.toUpperCase()}` : /[0-9]/.test(c) ? `Digit${c}` : c === ' ' ? 'Space' : c === '/' ? 'Slash' : c === '.' ? 'Period' : '';
                const windowsVirtualKeyCode = c === '/' ? 191 : c === '.' ? 190 : c === '#' ? 51 : c.toUpperCase().charCodeAt(0);
                await cdp.send('Input.dispatchKeyEvent', { type: 'keyDown', code, key: c, text: c, windowsVirtualKeyCode });
                await sleep(40);
                await cdp.send('Input.dispatchKeyEvent', { type: 'keyUp', code, key: c, windowsVirtualKeyCode });
                await sleep(40);
            }
        } else if (what === 'key' || what === 'hold') {
            const [key, held] = value.split(',');
            const code = key.length === 1 ? `Key${key.toUpperCase()}` : key;
            const windowsVirtualKeyCode = keyCodes[key] ?? key.toUpperCase().charCodeAt(0);
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyDown', code, key, windowsVirtualKeyCode, ...(key === 'Enter' ? { text: '\r' } : {}) });
            await sleep(held ? +held * 1000 : 60);
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyUp', code, key, windowsVirtualKeyCode });
            await sleep(100);
        } else if (what === 'ctrl') {
            const press = { code: `Key${value.toUpperCase()}`, key: value, windowsVirtualKeyCode: value.toUpperCase().charCodeAt(0), modifiers: 2 };
            const control = { code: 'ControlLeft', key: 'Control', windowsVirtualKeyCode: 17 };
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyDown', ...control, modifiers: 2 });
            await sleep(60);
            const commands = { c: ['copy'], v: ['paste'], x: ['cut'] }[value] ?? []; // the browser's own part of the key
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyDown', ...press, commands });
            await sleep(60);
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyUp', ...press });
            await cdp.send('Input.dispatchKeyEvent', { type: 'keyUp', ...control });
            await sleep(100);
        } else throw new Error(`unknown step ${step}`);
    }
    if (shotPath) await shoot(shotPath);

    // 7. Output
    const lastLogResult = await cdp.send('Runtime.evaluate', {
        expression: `(window.hailstoneLog ?? []).slice(-${+(getArg('log') ?? 25)})`, returnByValue: true
    });
    const lastLog = lastLogResult.result.value ?? [];

    const ok = firstFrameSeconds !== null && exceptions.length === 0;
    console.log(JSON.stringify({ ok, framesPerSecond, stepRates, sound, evals, wasmMB: +wasmMB, firstFrameSeconds, errors, lastLog }, null, 1));
    clearTimeout(watchdog);
    process.exitCode = ok ? 0 : 1;
} catch (err) {
    console.log(JSON.stringify({ ok: false, error: err.message }));
    process.exitCode = 1;
} finally {
    clearTimeout(watchdog);
    await cleanUp();
}
process.exit();
