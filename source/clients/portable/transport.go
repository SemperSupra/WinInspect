// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Mark E. DeYoung

package main

import (
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/netip"
	"os"
	"time"
)

const (
	requestID      = "wi-portable-1"
	maxFrame       = 10 * 1024 * 1024
	maxHello       = 64 * 1024
	requestTimeout = 30 * time.Second
)

// RPCOutcomeError distinguishes a correlated refusal from an uncertain dispatch.
// A caller must not automatically retry an uncertain request.
type RPCOutcomeError struct {
	Code string `json:"code"`
	Message string `json:"message"`
}

func (e *RPCOutcomeError) Error() string {
	return e.Code + ": " + e.Message
}

func unknownOutcome() *RPCOutcomeError {
	return &RPCOutcomeError{"E_OUTCOME_UNKNOWN", "Request outcome unknown; verify before retrying"}
}

type tlsOptions struct {
	ca, cert, key, serverName string
}

func (o tlsOptions) config() (*tls.Config, error) {
	if o.ca == "" || o.cert == "" || o.key == "" {
		return nil, fmt.Errorf("TLS requires -ca, -cert, and -key together")
	}
	caPEM, err := os.ReadFile(o.ca)
	if err != nil {
		return nil, fmt.Errorf("read server trust bundle: %w", err)
	}
	roots := x509.NewCertPool()
	if !roots.AppendCertsFromPEM(caPEM) {
		return nil, fmt.Errorf("server trust bundle contains no certificates")
	}
	identity, err := tls.LoadX509KeyPair(o.cert, o.key)
	if err != nil {
		return nil, fmt.Errorf("load client identity: %w", err)
	}
	return &tls.Config{
		MinVersion:   tls.VersionTLS13,
		MaxVersion:   tls.VersionTLS13,
		RootCAs:      roots,
		Certificates: []tls.Certificate{identity},
		ServerName:   o.serverName,
	}, nil
}

func allowPlain(addr, method string) bool {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return false
	}
	ip, err := netip.ParseAddr(host)
	return err == nil && ip.IsLoopback() && (method == "daemon.health" || method == "window.listTop")
}

func request(addr string, options tlsOptions, method string, params map[string]interface{}) ([]byte, error) {
	deadline := time.Now().Add(requestTimeout)
	dialer := net.Dialer{Deadline: deadline}
	var conn net.Conn
	var err error
	if options == (tlsOptions{}) {
		if !allowPlain(addr, method) {
			return nil, fmt.Errorf("TLS client identity required outside numeric loopback health/top")
		}
		conn, err = dialer.Dial("tcp", addr)
	} else {
		config, configErr := options.config()
		if configErr != nil {
			return nil, configErr
		}
		conn, err = tls.DialWithDialer(&dialer, "tcp", addr, config)
	}
	if err != nil {
		return nil, fmt.Errorf("connect to daemon: %w", err)
	}
	defer conn.Close()
	if err := conn.SetDeadline(deadline); err != nil {
		return nil, fmt.Errorf("set request deadline: %w", err)
	}
	return exchange(conn, method, params)
}

func exchange(conn io.ReadWriter, method string, params map[string]interface{}) ([]byte, error) {
	helloFrame, err := readFrame(conn, maxHello)
	if err != nil {
		return nil, fmt.Errorf("read daemon hello: %w", err)
	}
	var hello struct {
		Type    string          `json:"type"`
		Version string          `json:"version"`
		Nonce   json.RawMessage `json:"nonce"`
	}
	if err := json.Unmarshal(helloFrame, &hello); err != nil || hello.Type != "hello" || hello.Version != ProtocolVersion {
		return nil, fmt.Errorf("invalid daemon hello or unsupported protocol version")
	}
	if len(hello.Nonce) != 0 {
		return nil, fmt.Errorf("legacy SSH challenge is unsupported; use the certificate-only TLS listener")
	}

	payload, err := json.Marshal(struct {
		ID     string                 `json:"id"`
		Method string                 `json:"method"`
		Params map[string]interface{} `json:"params"`
	}{requestID, method, params})
	if err != nil {
		return nil, fmt.Errorf("encode request: %w", err)
	}
	// Reject an invalid local frame before marking a possible dispatch.
	if len(payload) == 0 || len(payload) > maxFrame {
		return nil, fmt.Errorf("invalid request frame size")
	}
	if err := writeFrame(conn, payload); err != nil {
		return nil, unknownOutcome()
	}
	reply, err := readFrame(conn, maxFrame)
	if err != nil {
		return nil, unknownOutcome()
	}
	var response struct {
		ID string `json:"id"`
		OK *bool  `json:"ok"`
		Error struct {
			Code string `json:"code"`
			Message string `json:"message"`
		} `json:"error"`
	}
	if err := json.Unmarshal(reply, &response); err != nil || response.ID != requestID || response.OK == nil {
		return nil, unknownOutcome()
	}
	if !*response.OK {
		code := response.Error.Code
		if code == "" {
			code = "E_DAEMON_REJECTED"
		}
		message := response.Error.Message
		if message == "" {
			message = "Daemon rejected request"
		}
		return nil, &RPCOutcomeError{code, message}
	}
	return reply, nil
}

func readFrame(reader io.Reader, limit uint32) ([]byte, error) {
	var header [4]byte
	if _, err := io.ReadFull(reader, header[:]); err != nil {
		return nil, err
	}
	size := binary.BigEndian.Uint32(header[:])
	if size == 0 || size > limit {
		return nil, fmt.Errorf("invalid, oversized, or unsupported compressed frame")
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(reader, payload); err != nil {
		return nil, err
	}
	return payload, nil
}

func writeFrame(writer io.Writer, payload []byte) error {
	if len(payload) == 0 || len(payload) > maxFrame {
		return fmt.Errorf("invalid request frame size")
	}
	var header [4]byte
	binary.BigEndian.PutUint32(header[:], uint32(len(payload)))
	for _, part := range [][]byte{header[:], payload} {
		for len(part) > 0 {
			n, err := writer.Write(part)
			if err != nil {
				return err
			}
			if n == 0 {
				return io.ErrShortWrite
			}
			part = part[n:]
		}
	}
	return nil
}
