// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestSolariumOffAndBack(t *testing.T) {
	for _, format := range []int{plist.XMLFormat, plist.BinaryFormat} {
		root := t.TempDir()
		file := filepath.Join(root, featureFlagsDir, "SwiftUI.plist")
		if err := os.MkdirAll(filepath.Dir(file), 0o755); err != nil {
			t.Fatal(err)
		}
		// A domain's file as a firmware has one: the feature and something else of it.
		firmware, err := plist.Marshal(map[string]any{
			"Solarium": map[string]any{"DevelopmentPhase": "FeatureComplete"},
			"Other":    map[string]any{"Enabled": true},
		}, format)
		if err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(file, firmware, 0o644); err != nil {
			t.Fatal(err)
		}
		if _, set, changed, err := featureFlag(root, "SwiftUI", "Solarium"); err != nil || set || changed {
			t.Fatalf("before: set %v changed %v %v", set, changed, err)
		}
		if err := setFeatureFlag(root, "SwiftUI", "Solarium", false); err != nil {
			t.Fatal(err)
		}
		raw, _ := os.ReadFile(file)
		var doc map[string]any
		got, err := plist.Unmarshal(raw, &doc)
		if err != nil || got != format {
			t.Fatalf("format %d -> %d, %v", format, got, err)
		}
		s := doc["Solarium"].(map[string]any)
		if s["Enabled"] != false || s["DevelopmentPhase"] != "FeatureComplete" {
			t.Errorf("Solarium = %#v", s)
		}
		if doc["Other"].(map[string]any)["Enabled"] != true {
			t.Errorf("Other = %#v", doc["Other"])
		}
		if on, set, changed, err := featureFlag(root, "SwiftUI", "Solarium"); err != nil || on || !set || !changed {
			t.Errorf("after: on %v set %v changed %v %v", on, set, changed, err)
		}
		// On again, then as the firmware had it: its own bytes.
		if err := setFeatureFlag(root, "SwiftUI", "Solarium", true); err != nil {
			t.Fatal(err)
		}
		if err := restoreFeatureFlags(root, "SwiftUI"); err != nil {
			t.Fatal(err)
		}
		if raw, _ := os.ReadFile(file); !bytes.Equal(raw, firmware) {
			t.Error("the firmware's file did not come back")
		}
		if _, err := os.Stat(filepath.Join(root, featureFlagsKept, "SwiftUI.plist")); err == nil {
			t.Error("the kept copy is still there")
		}
	}
}

func TestFeatureFlagWithoutTheFirmwaresFile(t *testing.T) {
	root := t.TempDir()
	if err := setFeatureFlag(root, "SwiftUI", "Solarium", false); err != nil {
		t.Fatal(err)
	}
	if on, set, _, err := featureFlag(root, "SwiftUI", "Solarium"); err != nil || on || !set {
		t.Errorf("on %v set %v %v", on, set, err)
	}
	if err := restoreFeatureFlags(root, "SwiftUI"); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(root, featureFlagsDir, "SwiftUI.plist")); !os.IsNotExist(err) {
		t.Errorf("a file the firmware does not have is left: %v", err)
	}
}
