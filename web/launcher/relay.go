package main

// The browser's WebSockets: /udp, one for each UDP socket the game wants (docs/web.md "The gateway"; web/serve.py speaks
// the same messages), and /alive, which tells the launcher that a page is open.

import (
	"bufio"
	"context"
	"crypto/sha1"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/http"
	"net/netip"
	"regexp"
	"slices"
	"strings"
	"sync"
	"time"
)

const (
	maxMessage    = 70000 // a UDP datagram and its address
	pingEvery     = 20 * time.Second
	silentFor     = 60 * time.Second
	writeWithin   = 10 * time.Second
	maxWebSockets = 64

	opContinuation = 0
	opText         = 1
	opBinary       = 2
	opClose        = 8
	opPing         = 9
	opPong         = 10

	msgDatagram  = 1
	msgLookup    = 2 // from the page
	msgAddresses = 2 // to the page
	msgError     = 3
)

// closeError ends a connection with a WebSocket close code.
type closeError struct {
	code uint16
	text string
}

func (e closeError) Error() string { return e.text }

type webSocket struct {
	conn  net.Conn
	in    *bufio.Reader
	write sync.Mutex
}

func (ws *webSocket) send(opcode byte, payload []byte) error {
	head := []byte{0x80 | opcode}
	switch {
	case len(payload) < 126:
		head = append(head, byte(len(payload)))
	case len(payload) < 65536:
		head = binary.BigEndian.AppendUint16(append(head, 126), uint16(len(payload)))
	default:
		head = binary.BigEndian.AppendUint64(append(head, 127), uint64(len(payload)))
	}
	ws.write.Lock()
	defer ws.write.Unlock()
	ws.conn.SetWriteDeadline(time.Now().Add(writeWithin))
	_, err := ws.conn.Write(append(head, payload...))
	return err
}

func (ws *webSocket) frame(have int) (fin bool, opcode byte, payload []byte, err error) {
	var head [2]byte
	if _, err = io.ReadFull(ws.in, head[:]); err != nil {
		return
	}
	fin, opcode = head[0]&0x80 != 0, head[0]&15
	if head[0]&0x70 != 0 || !slices.Contains([]byte{opContinuation, opText, opBinary, opClose, opPing, opPong}, opcode) {
		err = closeError{1002, "unknown frame"}
		return
	}
	if head[1]&0x80 == 0 {
		err = closeError{1002, "unmasked frame"}
		return
	}
	length := uint64(head[1] & 127)
	if opcode >= opClose && (length > 125 || !fin) {
		err = closeError{1002, "bad control frame"}
		return
	}
	var wide [8]byte
	switch length {
	case 126:
		_, err = io.ReadFull(ws.in, wide[6:])
		length = binary.BigEndian.Uint64(wide[:])
	case 127:
		_, err = io.ReadFull(ws.in, wide[:])
		length = binary.BigEndian.Uint64(wide[:])
	}
	if err != nil {
		return
	}
	// Before anything is made for the payload, so a length alone cannot take memory.
	if length > maxMessage || opcode < opClose && uint64(have)+length > maxMessage {
		err = closeError{1009, "message too long"}
		return
	}
	var mask [4]byte
	if _, err = io.ReadFull(ws.in, mask[:]); err != nil {
		return
	}
	payload = make([]byte, length)
	if _, err = io.ReadFull(ws.in, payload); err != nil {
		return
	}
	for i := range payload {
		payload[i] ^= mask[i&3]
	}
	return
}

// run gives each whole binary message to `message` until the connection ends. True: it was lost, not closed.
func (ws *webSocket) run(message func([]byte) error) (lost bool) {
	stop := make(chan struct{})
	defer close(stop)
	go func() {
		tick := time.NewTicker(pingEvery)
		defer tick.Stop()
		for {
			select {
			case <-stop:
				return
			case <-tick.C:
				if ws.send(opPing, nil) != nil {
					ws.conn.Close()
					return
				}
			}
		}
	}()
	var whole []byte
	started := false
	for {
		ws.conn.SetReadDeadline(time.Now().Add(silentFor))
		fin, opcode, payload, err := ws.frame(len(whole))
		if err == nil {
			switch opcode {
			case opClose:
				if len(payload) > 2 {
					payload = payload[:2]
				}
				ws.send(opClose, payload)
				return false
			case opPing:
				err = ws.send(opPong, payload)
			case opPong:
			case opText:
				err = closeError{1003, "text"}
			default:
				if (opcode == opContinuation) != started {
					err = closeError{1002, "fragments out of order"}
					break
				}
				started = !fin
				whole = append(whole, payload...)
				if fin {
					err = message(whole)
					whole = nil
				}
			}
		}
		var refusal closeError
		if errors.As(err, &refusal) {
			ws.sayGoodbye(refusal.code)
			return false
		}
		if err != nil {
			return true
		}
	}
}

// Closing with bytes unread resets the connection, and the page may then never see the code.
func (ws *webSocket) sayGoodbye(code uint16) {
	ws.send(opClose, binary.BigEndian.AppendUint16(nil, code))
	if tcp, ok := ws.conn.(*net.TCPConn); ok {
		tcp.CloseWrite()
	}
	ws.conn.SetReadDeadline(time.Now().Add(time.Second))
	io.CopyN(io.Discard, ws.in, 1<<20)
}

var linkName = regexp.MustCompile(`^hailstone-[0-9a-f]{32}$`)

// accept answers the handshake; the caller has checked who asks. The name is the page's for its UDP sockets, or "".
func acceptWebSocket(w http.ResponseWriter, r *http.Request) (*webSocket, string) {
	key := r.Header.Get("Sec-WebSocket-Key")
	if !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") || key == "" || r.Header.Get("Sec-WebSocket-Version") != "13" {
		http.Error(w, "WebSocket only", http.StatusBadRequest)
		return nil, ""
	}
	name := r.Header.Get("Sec-WebSocket-Protocol")
	if !linkName.MatchString(name) {
		name = ""
	}
	conn, buffered, err := http.NewResponseController(w).Hijack()
	if err != nil {
		http.Error(w, "no WebSocket here", http.StatusInternalServerError)
		return nil, ""
	}
	conn.SetDeadline(time.Now().Add(writeWithin))
	sum := sha1.Sum([]byte(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
	answer := "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
		base64.StdEncoding.EncodeToString(sum[:]) + "\r\n"
	if name != "" {
		answer += "Sec-WebSocket-Protocol: " + name + "\r\n"
	}
	if _, err := io.WriteString(conn, answer+"\r\n"); err != nil {
		conn.Close()
		return nil, ""
	}
	return &webSocket{conn: conn, in: buffered.Reader}, name
}

// ports are the UDP sockets of one of the page's sockets. They outlive a lost WebSocket: the game server knows the
// player by the address they send from.
type ports struct {
	mutex   sync.Mutex
	sockets [2]*net.UDPConn // IPv4, IPv6
	peers   map[netip.AddrPort]bool
	page    *webSocket // the one that has them now
	expiry  *time.Timer
	closed  bool
}

func (p *ports) close() {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	p.closed = true
	for _, udp := range p.sockets {
		if udp != nil {
			udp.Close()
		}
	}
}

// links has the ports by the page's random name for them.
type links struct {
	keep   time.Duration
	mutex  sync.Mutex
	byName map[string]*ports
}

func (l *links) take(name string, page *webSocket) *ports {
	l.mutex.Lock()
	defer l.mutex.Unlock()
	p := l.byName[name]
	if p == nil {
		p = &ports{peers: map[netip.AddrPort]bool{}}
		if name != "" {
			l.byName[name] = p
		}
	}
	if p.expiry != nil {
		p.expiry.Stop()
		p.expiry = nil
	}
	p.mutex.Lock()
	before := p.page
	p.page = page
	p.mutex.Unlock()
	if before != nil { // the page came back before its old connection was missed
		before.conn.Close()
	}
	return p
}

func (l *links) leave(name string, p *ports, page *webSocket, keep bool) {
	l.mutex.Lock()
	defer l.mutex.Unlock()
	p.mutex.Lock()
	mine := p.page == page
	if mine {
		p.page = nil
	}
	used := p.sockets[0] != nil || p.sockets[1] != nil
	p.mutex.Unlock()
	if !mine {
		return
	}
	if keep && name != "" && used {
		var timer *time.Timer
		timer = time.AfterFunc(l.keep, func() {
			l.mutex.Lock()
			defer l.mutex.Unlock()
			if p.expiry == timer { // not taken up again meanwhile
				delete(l.byName, name)
				p.close()
			}
		})
		p.expiry = timer
		return
	}
	delete(l.byName, name)
	p.close()
}

func (l *links) serve(ws *webSocket, name string) {
	defer ws.conn.Close()
	p := l.take(name, ws)
	lost := ws.run(func(message []byte) error { return p.fromPage(ws, message) })
	l.leave(name, p, ws, lost)
}

func mayReceive(to netip.AddrPort) bool {
	a := to.Addr()
	return to.Port() != 0 && !a.IsMulticast() && !a.IsUnspecified() && a != netip.AddrFrom4([4]byte{255, 255, 255, 255})
}

func (p *ports) fromPage(ws *webSocket, m []byte) error {
	if len(m) > 0 && m[0] == msgLookup {
		if len(m) == 1 || len(m) > 254 {
			return closeError{1002, "not a host name"}
		}
		return ws.send(opBinary, lookUp(string(m[1:])))
	}
	size := 0
	if len(m) > 1 && m[0] == msgDatagram {
		size = map[byte]int{4: 4, 6: 16}[m[1]]
	}
	if size == 0 || len(m) < 4+size {
		return closeError{1002, "unknown message"}
	}
	address, _ := netip.AddrFromSlice(m[2 : 2+size])
	// An IPv4 address written as IPv6 is the IPv4 address: a rule must not be passed around by its spelling.
	to := netip.AddrPortFrom(address.Unmap(), binary.BigEndian.Uint16(m[2+size:]))
	if !mayReceive(to) {
		return nil
	}
	if udp := p.socket(to); udp != nil {
		udp.WriteToUDPAddrPort(m[4+size:], to) // unreachable or a full buffer: UDP may lose it
	}
	return nil
}

// socket is the one for this address's family, made at the first datagram. Whoever was sent to may answer.
func (p *ports) socket(to netip.AddrPort) *net.UDPConn {
	p.mutex.Lock()
	defer p.mutex.Unlock()
	if p.closed {
		return nil
	}
	at, network := 0, "udp4"
	if to.Addr().Is6() {
		at, network = 1, "udp6"
	}
	if p.sockets[at] == nil {
		udp, err := net.ListenUDP(network, nil)
		if err != nil {
			return nil
		}
		udp.SetReadBuffer(0x200000) // platform/udp_socket.cpp says why
		p.sockets[at] = udp
		go p.fromGame(udp)
	}
	p.peers[to] = true
	return p.sockets[at]
}

func (p *ports) fromGame(udp *net.UDPConn) {
	buffer := make([]byte, 65536)
	for {
		n, from, err := udp.ReadFromUDPAddrPort(buffer)
		if errors.Is(err, net.ErrClosed) {
			return
		}
		if err != nil { // an earlier datagram found no one there (Windows)
			time.Sleep(time.Millisecond)
			continue
		}
		from = netip.AddrPortFrom(from.Addr().Unmap().WithZone(""), from.Port())
		p.mutex.Lock()
		page, known := p.page, p.peers[from]
		p.mutex.Unlock()
		if page == nil || !known {
			continue
		}
		m := append([]byte{msgDatagram}, packed(from.Addr())...)
		m = binary.BigEndian.AppendUint16(m, from.Port())
		page.send(opBinary, append(m, buffer[:n]...))
	}
}

func packed(a netip.Addr) []byte {
	family := byte(6)
	if a.Is4() {
		family = 4
	}
	return append([]byte{family}, a.AsSlice()...)
}

func lookUp(host string) []byte {
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()
	found, err := net.DefaultResolver.LookupNetIP(ctx, "ip", host)
	if err != nil {
		text := err.Error()
		var dns *net.DNSError
		if errors.As(err, &dns) {
			text = dns.Err
		}
		return append([]byte{msgError}, text...)
	}
	for i := range found {
		found[i] = found[i].Unmap().WithZone("") // the messages have no room for a link-local address's interface
	}
	slices.SortStableFunc(found, func(a, b netip.Addr) int { return a.BitLen() - b.BitLen() }) // IPv4 first
	answer := []byte{msgAddresses}
	for _, a := range slices.Compact(found) {
		answer = append(answer, packed(a)...)
	}
	return answer
}
