// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"regexp"

	"github.com/blacktop/go-plist"
)

// A feature flag of the firmware's, in its domain's file in the root:
// /System/Library/FeatureFlags/Domain/DOMAIN.plist, a dictionary of features, each one a
// dictionary whose Enabled turns it on or off. What one does on a jailbroken iPhone with
// the System volume mounted writable ("mount -o rw /", then Enabled under the feature);
// here the root is a directory of the app's, written as it is, and the change holds from
// the next boot. Solarium, in SwiftUI's domain, is iOS's Liquid Glass design: off, the
// system draws as it did before it.
//
//	fwprep featureflag -root DIR -domain SwiftUI -feature Solarium -enabled false|true|default
//	fwprep featureflag -root DIR -domain SwiftUI -feature Solarium      (says how it is set)
//
// The firmware's file is kept the first time one of its flags is changed (featureflags/ beside
// the registry), and -enabled default puts it back as it was.
const (
	featureFlagsDir  = "System/Library/FeatureFlags/Domain"
	featureFlagsKept = registryDir + "/featureflags"
)

var flagName = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]*$`)

func featureFlagCmd(args []string) error {
	fl := flag.NewFlagSet("featureflag", flag.ExitOnError)
	root := fl.String("root", "", "the root")
	domain := fl.String("domain", "", "the domain: the file's name without .plist (SwiftUI)")
	feature := fl.String("feature", "", "the feature (Solarium)")
	enabled := fl.String("enabled", "", "true, false, or default: as the firmware has it")
	fl.Parse(args)
	if *root == "" || fl.NArg() != 0 || !flagName.MatchString(*domain) || !flagName.MatchString(*feature) {
		usage()
	}
	switch *enabled {
	case "":
		on, set, changed, err := featureFlag(*root, *domain, *feature)
		if err != nil {
			return err
		}
		state := "unset"
		if set {
			state = fmt.Sprint(on)
		}
		origin := "firmware"
		if changed {
			origin = "changed"
		}
		fmt.Println("featureflag", *domain, *feature, state, origin)
		return nil
	case "default":
		return restoreFeatureFlags(*root, *domain)
	case "true", "false":
		return setFeatureFlag(*root, *domain, *feature, *enabled == "true")
	}
	return fmt.Errorf("-enabled %q: true, false or default", *enabled)
}

func featureFlagPaths(root, domain string) (file, kept string) {
	return filepath.Join(root, featureFlagsDir, domain+".plist"), filepath.Join(root, featureFlagsKept, domain+".plist")
}

// featureFlag reads a flag: whether it is on, whether the file says at all, and whether
// fwprep changed the domain's file.
func featureFlag(root, domain, feature string) (on, set, changed bool, err error) {
	file, kept := featureFlagPaths(root, domain)
	_, kerr := os.Lstat(kept)
	changed = kerr == nil
	raw, err := os.ReadFile(file)
	if os.IsNotExist(err) {
		return false, false, changed, nil
	}
	if err != nil {
		return false, false, changed, err
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		return false, false, changed, fmt.Errorf("%s: %w", file, err)
	}
	f, _ := doc[feature].(map[string]any)
	on, set = f["Enabled"].(bool)
	return on, set, changed, nil
}

// setFeatureFlag sets the feature's Enabled, in the file's own format, keeping what else the
// file and the feature say.
func setFeatureFlag(root, domain, feature string, on bool) error {
	file, kept := featureFlagPaths(root, domain)
	raw, err := os.ReadFile(file)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	_, kerr := os.Lstat(kept)
	if os.IsNotExist(kerr) {
		// The firmware's, before the first change: an empty file where it has none.
		if err := os.MkdirAll(filepath.Dir(kept), 0o755); err != nil {
			return err
		}
		if err := writeFileAtomic(kept, raw); err != nil {
			return err
		}
	}
	doc := map[string]any{}
	format := plist.XMLFormat
	if len(raw) > 0 {
		if format, err = plist.Unmarshal(raw, &doc); err != nil {
			return fmt.Errorf("%s: %w", file, err)
		}
	}
	f, ok := doc[feature].(map[string]any)
	if !ok {
		if doc[feature] != nil {
			return fmt.Errorf("%s: %s is not a dictionary", file, feature)
		}
		f = map[string]any{}
		doc[feature] = f
	}
	if was, set := f["Enabled"].(bool); set && was == on && kerr == nil {
		return nil // as asked already (the app asks before every boot)
	}
	f["Enabled"] = on
	var out []byte
	if format == plist.XMLFormat {
		out, err = plist.MarshalIndent(doc, format, "\t")
	} else {
		out, err = plist.Marshal(doc, format)
	}
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(file), 0o755); err != nil {
		return err
	}
	return writeFileAtomic(file, out)
}

// restoreFeatureFlags puts the domain's file back as the firmware has it.
func restoreFeatureFlags(root, domain string) error {
	file, kept := featureFlagPaths(root, domain)
	raw, err := os.ReadFile(kept)
	if os.IsNotExist(err) {
		return nil // never changed
	}
	if err != nil {
		return err
	}
	if len(raw) == 0 {
		if err := os.Remove(file); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
	} else if err := writeFileAtomic(file, raw); err != nil {
		return err
	}
	return os.Remove(kept)
}
