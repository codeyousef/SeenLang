package commands

import (
	"archive/tar"
	"compress/gzip"
	"context"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func includedPackage(t *testing.T, root, name, identity, version, dependencies string) {
	t.Helper()
	writeTestFile(t, filepath.Join(root, "Seen.toml"), "manifest-version = 1\n\n[project]\nname = \""+name+"\"\nversion = \""+version+
		"\"\nlanguage = \"en\"\nmodules = [\"src/mod.seen\"]\nlicense = \"MIT\"\nrepository = \"https://github.com/codeyousef/SeenLang\"\n\n"+
		"[package]\nidentity = \""+identity+"\"\nvisibility = \"public\"\ninclude = [\"src/**/*.seen\", \"LICENSE\"]\nassets = []\ncapabilities = []\n\n"+
		"[dependencies]\n"+dependencies)
	writeTestFile(t, filepath.Join(root, "src", "mod.seen"), "pub fun value() r: Int { return 1 }\n")
	writeTestFile(t, filepath.Join(root, "LICENSE"), "MIT\n")
}

func includedMapRows(t *testing.T, project string) []string {
	t.Helper()
	mapBytes, err := os.ReadFile(filepath.Join(project, ".seen", "package-map.tsv"))
	if err != nil {
		t.Fatal(err)
	}
	return strings.Split(strings.TrimSuffix(strings.TrimPrefix(string(mapBytes), packageMapHeader), "\n"), "\n")
}

// Like Gradle's includeBuild: a Seen.settings.toml above the project
// substitutes registry dependencies with the tree's own packages, for the
// root and for the included packages' own registry dependencies, with no
// hosted resolution. Manifests keep registry coordinates, so pack is
// unchanged.
func TestIncludedBuildsSubstituteRegistryDependencies(t *testing.T) {
	root := t.TempDir()
	writeTestFile(t, filepath.Join(root, "Seen.settings.toml"), "include-builds = [\"packages/*\"]\n")
	includedPackage(t, filepath.Join(root, "packages", "base"), "base", "seen/base", "0.2.1", "")
	includedPackage(t, filepath.Join(root, "packages", "mid"), "mid", "seen/mid", "0.1.0",
		"base = { package = \"seen/base\", version = \"^0.2.0\" }\n")
	project := filepath.Join(root, "packages", "app")
	includedPackage(t, project, "app", "seen/app", "0.1.0", "mid = { package = \"seen/mid\", version = \"^0.1.0\" }\n")

	defer thawLocalState(project)
	if code, stderr := runBackend(t, "fetch", filepath.Join(project, "Seen.toml"), "--offline", "--quiet"); code != 0 {
		t.Fatalf("fetch code=%d stderr=%s", code, stderr)
	}
	rows := includedMapRows(t, project)
	if len(rows) != 2 {
		t.Fatalf("rows=%q", rows)
	}
	aliases := map[string]bool{}
	for _, row := range rows {
		fields := strings.Split(row, "\t")
		if len(fields) != 4 || !strings.HasPrefix(fields[2], filepath.Join(project, ".seen", "views")+string(filepath.Separator)) {
			t.Fatalf("row=%q", row)
		}
		aliases[fields[1]] = true
	}
	if !aliases["mid"] || !aliases["base"] {
		t.Fatalf("rows=%q", rows)
	}

	archivePath := filepath.Join(root, "app-0.1.0.seenpkg.tgz")
	if _, err := Pack(context.Background(), project, archivePath); err != nil {
		t.Fatal(err)
	}
	if packed := archiveMember(t, archivePath, "Seen.toml"); !strings.Contains(packed, `mid = { package = "seen/mid", version = "^0.1.0" }`) {
		t.Fatalf("packed manifest:\n%s", packed)
	}
}

// An included build whose version the requirement rejects is an error, not
// a silent fallback to the registry; two checkouts may not provide one
// identity; settings entries stay inside the settings directory.
func TestIncludedBuildsRejectMismatches(t *testing.T) {
	for name, setup := range map[string]func(root string){
		"version": func(root string) {
			writeTestFile(t, filepath.Join(root, "Seen.settings.toml"), "include-builds = [\"packages/*\"]\n")
			includedPackage(t, filepath.Join(root, "packages", "base"), "base", "seen/base", "0.3.0", "")
		},
		"duplicate": func(root string) {
			writeTestFile(t, filepath.Join(root, "Seen.settings.toml"), "include-builds = [\"packages/*\", \"vendor/*\"]\n")
			includedPackage(t, filepath.Join(root, "packages", "base"), "base", "seen/base", "0.2.0", "")
			includedPackage(t, filepath.Join(root, "vendor", "base"), "base", "seen/base", "0.2.0", "")
		},
		"escape": func(root string) {
			writeTestFile(t, filepath.Join(root, "Seen.settings.toml"), "include-builds = [\"../elsewhere/*\"]\n")
		},
		"unknown-key": func(root string) {
			writeTestFile(t, filepath.Join(root, "Seen.settings.toml"), "include-build = [\"packages/*\"]\n")
		},
	} {
		t.Run(name, func(t *testing.T) {
			root := t.TempDir()
			setup(root)
			project := filepath.Join(root, "packages", "app")
			includedPackage(t, project, "app", "seen/app", "0.1.0", "base = { package = \"seen/base\", version = \"^0.2.0\" }\n")
			defer thawLocalState(project)
			if code, _ := runBackend(t, "fetch", filepath.Join(project, "Seen.toml"), "--offline", "--quiet"); code == 0 {
				t.Fatal("fetch accepted the composite build")
			}
		})
	}
}

// The manifest form stays registry-only: a path beside package and
// version is two sources.
func TestRegistryDependencyRejectsPath(t *testing.T) {
	root := t.TempDir()
	project := filepath.Join(root, "app")
	includedPackage(t, project, "app", "seen/app", "0.1.0", "base = { package = \"seen/base\", version = \"^0.2.0\", path = \"../base\" }\n")
	defer thawLocalState(project)
	if code, _ := runBackend(t, "fetch", filepath.Join(project, "Seen.toml"), "--offline", "--quiet"); code == 0 {
		t.Fatal("fetch accepted a registry dependency with a path")
	}
}

func archiveMember(t *testing.T, archivePath, name string) string {
	t.Helper()
	file, err := os.Open(archivePath)
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	zipped, err := gzip.NewReader(file)
	if err != nil {
		t.Fatal(err)
	}
	reader := tar.NewReader(zipped)
	for {
		header, err := reader.Next()
		if err == io.EOF {
			t.Fatalf("archive has no %s", name)
		}
		if err != nil {
			t.Fatal(err)
		}
		if header.Name == name {
			content, err := io.ReadAll(reader)
			if err != nil {
				t.Fatal(err)
			}
			return string(content)
		}
	}
}
