//go:build quick

package main

import "time"

// For update_test.go's launchers, which end soon after it.
func init() { nextPageWithin = 5 * time.Second }
