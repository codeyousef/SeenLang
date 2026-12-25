package commands

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"

	"github.com/SeenLang/SeenLang/tools/seen-pkg/internal/manifest"
	"github.com/SeenLang/SeenLang/tools/seen-pkg/internal/model"
	"github.com/SeenLang/SeenLang/tools/seen-pkg/internal/semver"
	"github.com/pelletier/go-toml/v2"
)

// Composite builds, as Gradle's settings.gradle.kts `includeBuild`: a
// Seen.settings.toml above a project names the package checkouts of its
// tree. A registry dependency whose identity one of them provides (at a
// version its requirement accepts) builds from that checkout; manifests
// keep only registry coordinates, so every package packs and publishes
// unchanged.
const settingsFileName = "Seen.settings.toml"

type includedBuild struct {
	root    string
	version semver.Version
}

type rawSettings struct {
	IncludeBuilds []string `toml:"include-builds"`
}

// findSettings returns the nearest Seen.settings.toml at or above
// projectRoot, or "" when the project is not part of a composite build.
func findSettings(projectRoot string) string {
	directory := projectRoot
	for {
		candidate := filepath.Join(directory, settingsFileName)
		if info, err := os.Stat(candidate); err == nil && info.Mode().IsRegular() {
			return candidate
		}
		parent := filepath.Dir(directory)
		if parent == directory {
			return ""
		}
		directory = parent
	}
}

// loadIncludedBuilds maps each included package identity to its checkout.
// Included directories without a [package] table are not packages and are
// skipped; two checkouts providing one identity are an error.
func loadIncludedBuilds(projectRoot string) (map[string]includedBuild, error) {
	settingsPath := findSettings(projectRoot)
	if settingsPath == "" {
		return nil, nil
	}
	raw, err := os.ReadFile(settingsPath)
	if err != nil {
		return nil, err
	}
	var settings rawSettings
	decoder := toml.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&settings); err != nil {
		return nil, fmt.Errorf("%s: %w", settingsPath, err)
	}
	base := filepath.Dir(settingsPath)
	builds := map[string]includedBuild{}
	for _, pattern := range settings.IncludeBuilds {
		if pattern == "" || filepath.IsAbs(pattern) || strings.Contains(filepath.ToSlash(pattern), "..") {
			return nil, fmt.Errorf("%s: include-builds entry %q must be a path inside the settings directory", settingsPath, pattern)
		}
		matches, err := filepath.Glob(filepath.Join(base, filepath.FromSlash(pattern)))
		if err != nil {
			return nil, fmt.Errorf("%s: include-builds entry %q: %w", settingsPath, pattern, err)
		}
		sort.Strings(matches)
		for _, match := range matches {
			manifestPath := filepath.Join(match, "Seen.toml")
			if info, err := os.Stat(manifestPath); err != nil || !info.Mode().IsRegular() {
				continue
			}
			parsed, err := manifest.Load(manifestPath, manifest.Options{DefaultRegistryOrigin: "https://seen.dev.yousef.codes/packages"})
			if err != nil {
				return nil, fmt.Errorf("included build %s: %w", match, err)
			}
			if parsed.Package == nil {
				continue
			}
			version, err := semver.Parse(parsed.Project.Version)
			if err != nil {
				return nil, fmt.Errorf("included build %s: project.version: %w", match, err)
			}
			root, err := filepath.EvalSymlinks(match)
			if err != nil {
				return nil, err
			}
			if existing, duplicate := builds[parsed.Package.Identity]; duplicate && existing.root != root {
				return nil, fmt.Errorf("%s: %s and %s both provide %s", settingsPath, existing.root, root, parsed.Package.Identity)
			}
			builds[parsed.Package.Identity] = includedBuild{root: root, version: version}
		}
	}
	return builds, nil
}

// applyIncludedBuilds marks each registry dependency an included build
// provides with that checkout. The requester's own checkout never
// substitutes for itself.
func applyIncludedBuilds(builds map[string]includedBuild, requesterRoot string, dependencies []model.Dependency) ([]model.Dependency, error) {
	if len(builds) == 0 {
		return dependencies, nil
	}
	result := append([]model.Dependency(nil), dependencies...)
	for index, dependency := range result {
		if dependency.Kind != model.DependencyRegistry {
			continue
		}
		build, included := builds[dependency.Package]
		if !included || build.root == requesterRoot {
			continue
		}
		requirement, err := semver.ParseRequirement(dependency.Requirement)
		if err != nil {
			return nil, fmt.Errorf("dependency %q: %w", dependency.Alias, err)
		}
		if !requirement.Matches(build.version) {
			return nil, fmt.Errorf("dependency %q: included build %s is %s %s, which %s does not accept", dependency.Alias, build.root, dependency.Package, build.version, dependency.Requirement)
		}
		result[index].LocalPath = build.root
	}
	return result, nil
}
