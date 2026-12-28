// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Mark E. DeYoung

package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"strconv"
)

// Must match core/include/wininspect/types.hpp PROTOCOL_VERSION.
const ProtocolVersion = "0.4.0"

func main() {
	addr := flag.String("tcp", "127.0.0.1:1985", "Daemon TCP address")
	ca := flag.String("ca", "", "PEM server trust bundle")
	cert := flag.String("cert", "", "PEM client certificate and optional chain")
	key := flag.String("key", "", "PEM client private key")
	serverName := flag.String("server-name", "", "Expected TLS server name (defaults to the TCP host)")
	flag.Parse()

	args := flag.Args()
	if len(args) == 0 {
		flag.Usage()
		fmt.Fprintln(os.Stderr, "Commands include health, top, capture, tree, info, ps, and find-regex.")
		os.Exit(2)
	}

	method, params, err := commandRequest(args[0], args[1:])
	if err == nil {
		var response []byte
		response, err = request(*addr, tlsOptions{*ca, *cert, *key, *serverName}, method, params)
		if err == nil {
			err = checkBackendReceipt(method, response)
			if err == nil {
				fmt.Println(string(response))
				return
			}
		}
	}
	var outcome *RPCOutcomeError
	if errors.As(err, &outcome) {
		// Stable machine-readable failure on stderr; stdout is successful results only.
		_ = json.NewEncoder(os.Stderr).Encode(struct {
			OK bool `json:"ok"`
			Error *RPCOutcomeError `json:"error"`
		}{false, outcome})
	} else {
		fmt.Fprintf(os.Stderr, "Error: %v\n", err)
	}
	os.Exit(1)
}

func commandRequest(method string, args []string) (string, map[string]interface{}, error) {
	reqMethod := map[string]string{
		"capture":        "snapshot.capture",
		"top":            "window.listTop",
		"info":           "window.getInfo",
		"children":       "window.listChildren",
		"tree":           "window.getTree",
		"pick":           "window.pickAtPoint",
		"status":         "daemon.status",
		"health":         "daemon.health",
		"highlight":      "window.highlight",
		"set-prop":       "window.setProperty",
		"control-click":  "window.controlClick",
		"control-send":   "window.controlSend",
		"get-pixel":      "screen.getPixel",
		"pixel-search":   "screen.pixelSearch",
		"capture-region": "screen.capture",
		"ps":             "process.list",
		"kill":           "process.kill",
		"file-info":      "file.getInfo",
		"file-read":      "file.read",
		"find-regex":     "window.findRegex",
		"reg-read":       "reg.read",
		"reg-write":      "reg.write",
		"reg-delete":     "reg.delete",
		"clip-read":      "clipboard.read",
		"clip-write":     "clipboard.write",
		"svc-list":       "service.list",
		"svc-status":     "service.status",
		"svc-control":    "service.control",
		"env-get":        "env.get",
		"env-set":        "env.set",
		"wine-drives":    "wine.drives",
		"wine-overrides": "wine.overrides",
		"mutex-check":    "sync.checkMutex",
		"mutex-create":   "sync.createMutex",
		"mem-read":       "mem.read",
		"mem-write":      "mem.write",
	}[method]

	if reqMethod == "" {
		return "", nil, fmt.Errorf("unknown command: %s", method)
	}

	params := make(map[string]interface{})
	params["canonical"] = true
	params["protocol_version"] = ProtocolVersion

	// Positional contract for the audited commands. Never silently drop a
	// caller argument or send strings where the core expects numbers.
	badArgs := func(usage string) (string, map[string]interface{}, error) {
		return "", nil, &RPCOutcomeError{"E_INVALID_ARGUMENT", "Usage: " + usage}
	}
	coordinates := func(names []string, values []string) bool {
		for i, name := range names {
			n, err := strconv.ParseInt(values[i], 10, 32)
			if err != nil {
				return false
			}
			params[name] = n
		}
		return true
	}
	switch method {
	case "top", "status", "health", "ps", "clip-read", "svc-list", "env-get", "wine-drives", "wine-overrides":
		if len(args) != 0 {
			return badArgs(method)
		}
	case "capture":
		if len(args) != 0 {
			return badArgs("capture")
		}
		// Legacy CLI returns the opaque response; scoped selection needs a separate contract.
	case "info", "children", "highlight":
		if len(args) != 1 || args[0] == "" {
			return badArgs(method + " hwnd")
		}
		params["hwnd"] = args[0]
	case "tree":
		if len(args) > 1 || (len(args) == 1 && args[0] == "") {
			return badArgs("tree [hwnd]")
		}
		if len(args) == 1 {
			params["hwnd"] = args[0]
		}
	case "pick", "get-pixel":
		if len(args) != 2 || !coordinates([]string{"x", "y"}, args) {
			return badArgs(method + " x y")
		}
	case "capture-region", "pixel-search":
		want := 4
		if method == "pixel-search" { want = 7 }
		if len(args) != want || !coordinates([]string{"left", "top", "right", "bottom"}, args[:4]) ||
			params["right"].(int64) <= params["left"].(int64) ||
			params["bottom"].(int64) <= params["top"].(int64) {
			return badArgs(method + " left top right bottom [r g b for pixel-search]")
		}
		if method == "pixel-search" {
			for i, key := range []string{"r", "g", "b"} {
				n, err := strconv.ParseUint(args[4+i], 10, 8)
				if err != nil { return badArgs("pixel-search left top right bottom r g b") }
				params[key] = n
			}
		}
	case "find-regex":
		if len(args) > 2 { return badArgs("find-regex [title_regex] [class_regex]") }
		if len(args) > 0 { params["title_regex"] = args[0] }
		if len(args) > 1 { params["class_regex"] = args[1] }
	case "set-prop":
		if len(args) != 3 || args[0] == "" || args[1] == "" {
			return badArgs("set-prop hwnd name value")
		}
		params["hwnd"], params["name"], params["value"] = args[0], args[1], args[2]
	case "control-click":
		if len(args) != 3 || args[0] == "" || !coordinates([]string{"x", "y"}, args[1:]) {
			return badArgs("control-click hwnd x y")
		}
		params["hwnd"] = args[0]
	case "control-send":
		if len(args) != 2 || args[0] == "" { return badArgs("control-send hwnd text") }
		params["hwnd"], params["text"] = args[0], args[1]
	case "reg-read", "file-info", "file-read":
		if len(args) != 1 || args[0] == "" { return badArgs(method + " path") }
		params["path"] = args[0]
	case "svc-status", "mutex-check", "mutex-create":
		if len(args) != 1 || args[0] == "" { return badArgs(method + " name") }
		params["name"] = args[0]
	case "reg-write":
		if len(args) != 4 || args[0] == "" || args[2] == "" {
			return badArgs("reg-write path name type data")
		}
		params["path"], params["name"], params["type"], params["data"] = args[0], args[1], args[2], args[3]
	default:
		// Previously mapped but missing a verified argument/receipt contract.
		// Do not dispatch empty destructive requests. Restore only with
		// independent native authority and outcome qualification.
		return "", nil, &RPCOutcomeError{"E_UNSUPPORTED_CLIENT_CONTRACT", "Command not qualified in this portable client"}
	}

	return reqMethod, params, nil
}

// A successful envelope does not prove that an existing backend action worked.
// This is outcome validation, not permission to dispatch.
func checkBackendReceipt(method string, raw []byte) error {
	flags := map[string]string{
		"window.highlight": "highlighted",
		"window.setProperty": "ok",
		"window.controlClick": "sent",
		"window.controlSend": "sent",
		"reg.write": "ok",
		"sync.createMutex": "created",
	}
	flag, ok := flags[method]
	if !ok { return nil }
	var envelope struct {
		Result map[string]json.RawMessage `json:"result"`
	}
	if err := json.Unmarshal(raw, &envelope); err != nil { return unknownOutcome() }
	var confirmed *bool
	if err := json.Unmarshal(envelope.Result[flag], &confirmed); err != nil || confirmed == nil {
		return unknownOutcome()
	}
	if !*confirmed {
		return &RPCOutcomeError{"E_BACKEND_ACTION_UNCONFIRMED", "Backend action not confirmed; observe before retrying"}
	}
	return nil
}
