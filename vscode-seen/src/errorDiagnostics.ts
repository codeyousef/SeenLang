// Error Diagnostics Provider for Seen Language VSCode Extension
// Handles new error format from Alpha Phase compiler

import * as vscode from 'vscode';
import { spawn } from 'child_process';
import * as path from 'path';
import * as fs from 'fs';

export interface SeenError {
    code: string;
    severity: 'error' | 'warning' | 'note' | 'help';
    message: string;
    file: string;
    location: {
        line: number;
        column: number;
        length: number;
    };
    suggestions: string[];
}

export class SeenDiagnosticProvider {
    private diagnosticCollection: vscode.DiagnosticCollection;
    private errorDecorationType: vscode.TextEditorDecorationType;
    private warningDecorationType: vscode.TextEditorDecorationType;
    
    constructor() {
        this.diagnosticCollection = vscode.languages.createDiagnosticCollection('seen');
        
        // Create decoration types for inline error hints
        this.errorDecorationType = vscode.window.createTextEditorDecorationType({
            after: {
                color: new vscode.ThemeColor('errorForeground'),
                fontStyle: 'italic',
                margin: '0 0 0 1em'
            },
            isWholeLine: false
        });
        
        this.warningDecorationType = vscode.window.createTextEditorDecorationType({
            after: {
                color: new vscode.ThemeColor('editorWarning.foreground'),
                fontStyle: 'italic',
                margin: '0 0 0 1em'
            },
            isWholeLine: false
        });
    }
    
    public async updateDiagnostics(document: vscode.TextDocument): Promise<void> {
        if (document.languageId !== 'seen') {
            return;
        }
        
        const errors = await this.compileAndGetErrors(document);
        this.setDiagnostics(document.uri, errors);
        this.updateInlineDecorations(document, errors);
    }
    
    private async compileAndGetErrors(document: vscode.TextDocument): Promise<SeenError[]> {
        let checkedPath: string;
        try {
            checkedPath = await this.prepareDocumentForCheck(document);
        } catch (error) {
            const message = error instanceof Error ? error.message : String(error);
            return [{
                code: 'E005',
                severity: 'error',
                message: `Could not prepare project-local Seen check artifacts: ${message}`,
                file: document.fileName,
                location: { line: 1, column: 1, length: 1 },
                suggestions: []
            }];
        }
        return new Promise((resolve) => {
            const seenPath = vscode.workspace.getConfiguration('seen').get<string>('compiler.path', 'seen');
            const language = vscode.workspace.getConfiguration('seen').get<string>('language.default', 'en');
            const args = ['check', checkedPath, '--language', language];
            
            let output = '';
            const child = spawn(seenPath, args, {
                cwd: vscode.workspace.workspaceFolders?.[0].uri.fsPath
            });
            
            child.stdout.on('data', (data) => {
                output += data.toString();
            });

            child.stderr.on('data', (data) => {
                output += data.toString();
            });

            child.on('error', (error) => {
                output += `error: ${error.message}\n  --> ${checkedPath}:1:1\n`;
            });
            
            child.on('close', () => {
                try {
                    const errors = JSON.parse(output) as SeenError[];
                    resolve(errors);
                } catch {
                    // If not JSON, parse traditional error format as fallback
                    resolve(this.parseTraditionalErrors(output));
                } finally {
                    this.cleanupPreparedDocument(checkedPath, document.fileName);
                }
            });
        });
    }

    private async prepareDocumentForCheck(document: vscode.TextDocument): Promise<string> {
        if (!document.isDirty) {
            return document.fileName;
        }

        const artifactRoot = await this.findProjectArtifactRoot(document.uri);
        const scopeRoot = path.join(artifactRoot, 'vscode-check');
        await this.ensureContainedDirectory(artifactRoot, scopeRoot);
        const tempDir = await fs.promises.mkdtemp(path.join(scopeRoot, 'run.'));
        this.assertContainedPath(scopeRoot, tempDir);
        const tempPath = path.join(tempDir, path.basename(document.fileName));
        await fs.promises.writeFile(tempPath, document.getText(), 'utf8');
        return tempPath;
    }

    private async findProjectArtifactRoot(documentUri: vscode.Uri): Promise<string> {
        let current = path.dirname(documentUri.fsPath);
        const filesystemRoot = path.parse(current).root;
        while (current !== '') {
            const manifest = path.join(current, 'Seen.toml');
            try {
                const stat = await fs.promises.lstat(manifest);
                if (stat.isFile() && !stat.isSymbolicLink()) {
                    const seenRoot = path.join(current, '.seen');
                    const artifactRoot = path.join(seenRoot, 'agent-tools');
                    await this.ensureContainedDirectory(current, seenRoot);
                    await this.ensureContainedDirectory(seenRoot, artifactRoot);
                    return artifactRoot;
                }
            } catch (error) {
                const code = (error as NodeJS.ErrnoException).code;
                if (code !== 'ENOENT' && code !== 'ENOTDIR') {
                    throw error;
                }
            }
            if (current === filesystemRoot) {
                break;
            }
            const parent = path.dirname(current);
            if (parent === current) {
                break;
            }
            current = parent;
        }
        throw new Error('no enclosing Seen.toml was found');
    }

    private assertContainedPath(parent: string, candidate: string): void {
        const relative = path.relative(path.resolve(parent), path.resolve(candidate));
        if (!relative || relative.startsWith('..') || path.isAbsolute(relative)) {
            throw new Error(`artifact path escaped its project scope: ${candidate}`);
        }
    }

    private async ensureContainedDirectory(parent: string, candidate: string): Promise<void> {
        this.assertContainedPath(parent, candidate);
        try {
            const existing = await fs.promises.lstat(candidate);
            if (existing.isSymbolicLink() || !existing.isDirectory()) {
                throw new Error(`artifact path is not a real directory: ${candidate}`);
            }
        } catch (error) {
            const code = (error as NodeJS.ErrnoException).code;
            if (code !== 'ENOENT') {
                throw error;
            }
            await fs.promises.mkdir(candidate, { recursive: false });
            const created = await fs.promises.lstat(candidate);
            if (created.isSymbolicLink() || !created.isDirectory()) {
                throw new Error(`artifact directory validation failed: ${candidate}`);
            }
        }
    }

    private cleanupPreparedDocument(checkedPath: string, originalPath: string): void {
        if (checkedPath === originalPath) {
            return;
        }
        const runDirectory = path.dirname(checkedPath);
        const scopeRoot = path.dirname(runDirectory);
        if (path.basename(scopeRoot) !== 'vscode-check' ||
            path.basename(path.dirname(scopeRoot)) !== 'agent-tools' ||
            !path.basename(runDirectory).startsWith('run.')) {

            return;
        }
        try {
            this.assertContainedPath(scopeRoot, runDirectory);
        } catch {
            return;
        }
        fs.promises.lstat(runDirectory).then(stat => {
            if (!stat.isDirectory() || stat.isSymbolicLink()) {
                return;
            }
            return fs.promises.rm(runDirectory, { recursive: true, force: false });
        }).catch(() => {
            // A failed validated cleanup is left in the ignored project scope.
        });
    }
    
    private stripAnsi(text: string): string {
        // eslint-disable-next-line no-control-regex
        return text.replace(/\x1b\[[0-9;]*m/g, '');
    }

    private parseTraditionalErrors(output: string): SeenError[] {
        const errors: SeenError[] = [];
        const lines = output.split('\n').map(l => this.stripAnsi(l));

        // Rust-style format: "error: message" then "  --> file:line:col"
        const rustErrorRegex = /^(error|warning):\s*(.+)$/;
        // Structured format: "error[E_VALUE_TYPE]: message" or "error[E001]: message"
        const legacyErrorRegex = /^(error|warning)\[([A-Z0-9_]+)\]:\s*(.+)$/;
        const locationRegex = /^\s*-->\s*(?:file:\/\/\/?)?(.+):(\d+):(\d+)$/;
        // Caret span: lines like "   |     ^^^^"
        const caretRegex = /^\s*\|\s(\s*)(\^+)\s*$/;

        let currentError: Partial<SeenError> | null = null;

        for (const line of lines) {
            // Skip the "aborting due to N error(s)" summary line
            if (line.match(/^error:\s*aborting due to/)) {
                continue;
            }

            const legacyMatch = line.match(legacyErrorRegex);
            if (legacyMatch) {
                if (currentError && currentError.file) {
                    errors.push(currentError as SeenError);
                }
                currentError = {
                    severity: legacyMatch[1] as 'error' | 'warning',
                    code: legacyMatch[2],
                    message: legacyMatch[3],
                    suggestions: []
                };
                continue;
            }

            const rustMatch = line.match(rustErrorRegex);
            if (rustMatch) {
                if (currentError && currentError.file) {
                    errors.push(currentError as SeenError);
                }
                currentError = {
                    severity: rustMatch[1] as 'error' | 'warning',
                    code: '',
                    message: rustMatch[2],
                    suggestions: []
                };
                continue;
            }

            const locationMatch = line.match(locationRegex);
            if (locationMatch && currentError) {
                currentError.file = locationMatch[1];
                currentError.location = {
                    line: parseInt(locationMatch[2]),
                    column: parseInt(locationMatch[3]),
                    length: 1
                };
            }

            // Parse caret span to determine exact error column and length
            const caretMatch = line.match(caretRegex);
            if (caretMatch && currentError && currentError.location) {
                const leadingSpaces = caretMatch[1].length;
                const caretCount = caretMatch[2].length;
                if (leadingSpaces >= 0) {
                    currentError.location.column = leadingSpaces + 1;
                }
                if (caretCount >= 1) {
                    currentError.location.length = caretCount;
                }
            }

            // Parse help: lines
            if (line.includes('help:') && currentError) {
                const helpText = line.substring(line.indexOf('help:') + 5).trim();
                currentError.suggestions = currentError.suggestions || [];
                currentError.suggestions.push(helpText);
            }

            // Parse note: lines
            if (line.includes('note:') && currentError) {
                const noteText = line.substring(line.indexOf('note:') + 5).trim();
                currentError.suggestions = currentError.suggestions || [];
                currentError.suggestions.push(noteText);
            }
        }

        if (currentError && currentError.file) {
            errors.push(currentError as SeenError);
        }

        return errors;
    }
    
    private setDiagnostics(uri: vscode.Uri, errors: SeenError[]): void {
        const diagnostics: vscode.Diagnostic[] = [];
        
        for (const error of errors) {
            if (error.file !== uri.fsPath && !error.file.endsWith(path.basename(uri.fsPath))) {
                continue;
            }
            
            const range = new vscode.Range(
                error.location.line - 1,
                error.location.column - 1,
                error.location.line - 1,
                error.location.column - 1 + error.location.length
            );
            
            const severity = error.severity === 'error' 
                ? vscode.DiagnosticSeverity.Error
                : error.severity === 'warning'
                ? vscode.DiagnosticSeverity.Warning
                : vscode.DiagnosticSeverity.Information;
            
            const diagnostic = new vscode.Diagnostic(
                range,
                error.message,
                severity
            );
            
            diagnostic.code = error.code;
            diagnostic.source = 'seen';
            
            // Add related information for suggestions
            if (error.suggestions.length > 0) {
                diagnostic.relatedInformation = error.suggestions.map(suggestion => {
                    return new vscode.DiagnosticRelatedInformation(
                        new vscode.Location(uri, range),
                        suggestion
                    );
                });
            }
            
            diagnostics.push(diagnostic);
        }
        
        this.diagnosticCollection.set(uri, diagnostics);
    }
    
    private updateInlineDecorations(document: vscode.TextDocument, errors: SeenError[]): void {
        const editor = vscode.window.activeTextEditor;
        if (!editor || editor.document !== document) {
            return;
        }
        
        const errorDecorations: vscode.DecorationOptions[] = [];
        const warningDecorations: vscode.DecorationOptions[] = [];
        
        for (const error of errors) {
            if (error.file !== document.uri.fsPath && !error.file.endsWith(path.basename(document.uri.fsPath))) {
                continue;
            }
            
            const range = new vscode.Range(
                error.location.line - 1,
                error.location.column - 1,
                error.location.line - 1,
                error.location.column - 1 + error.location.length
            );
            
            // Create inline hint text
            let hintText = '';
            if (error.message.includes('expected') && error.message.includes('found')) {
                // For type mismatches, show compact inline hint
                const match = error.message.match(/expected\s+(\w+),\s+found\s+(\w+)/);
                if (match) {
                    hintText = `${match[2]} != ${match[1]}`;
                }
            } else if (error.message.includes('Undefined symbol')) {
                hintText = 'not found';
            }
            
            if (hintText) {
                const decoration: vscode.DecorationOptions = {
                    range,
                    renderOptions: {
                        after: {
                            contentText: ` // ${hintText}`
                        }
                    }
                };
                
                if (error.severity === 'error') {
                    errorDecorations.push(decoration);
                } else {
                    warningDecorations.push(decoration);
                }
            }
        }
        
        editor.setDecorations(this.errorDecorationType, errorDecorations);
        editor.setDecorations(this.warningDecorationType, warningDecorations);
    }
    
    public clearDiagnostics(uri: vscode.Uri): void {
        this.diagnosticCollection.delete(uri);
    }
    
    public dispose(): void {
        this.diagnosticCollection.dispose();
        this.errorDecorationType.dispose();
        this.warningDecorationType.dispose();
    }
}

// Quick fix provider for Seen errors
export class SeenQuickFixProvider implements vscode.CodeActionProvider {
    public provideCodeActions(
        document: vscode.TextDocument,
        range: vscode.Range,
        context: vscode.CodeActionContext
    ): vscode.CodeAction[] {
        const actions: vscode.CodeAction[] = [];
        
        for (const diagnostic of context.diagnostics) {
            if (diagnostic.source !== 'seen') {
                continue;
            }
            
            // Type mismatch quick fixes
            if (diagnostic.message.includes('Type mismatch') || diagnostic.message.includes('expected')) {
                const match = diagnostic.message.match(/expected\s+(\w+),\s+(?:got|found)\s+(\w+)/);
                if (match) {
                    const [, expected, found] = match;

                    if (expected === 'Int' && found === 'String') {
                        const fix = new vscode.CodeAction(
                            'Convert to Int with parseInt()',
                            vscode.CodeActionKind.QuickFix
                        );
                        fix.edit = new vscode.WorkspaceEdit();
                        const text = document.getText(diagnostic.range);
                        fix.edit.replace(document.uri, diagnostic.range, `parseInt(${text})`);
                        actions.push(fix);
                    } else if (expected === 'String' && found === 'Int') {
                        const fix = new vscode.CodeAction(
                            'Convert to String with .toString()',
                            vscode.CodeActionKind.QuickFix
                        );
                        fix.edit = new vscode.WorkspaceEdit();
                        const text = document.getText(diagnostic.range);
                        fix.edit.replace(document.uri, diagnostic.range, `${text}.toString()`);
                        actions.push(fix);
                    } else if (expected === 'Float' && found === 'Int') {
                        const fix = new vscode.CodeAction(
                            'Convert to Float with .toFloat()',
                            vscode.CodeActionKind.QuickFix
                        );
                        fix.edit = new vscode.WorkspaceEdit();
                        const text = document.getText(diagnostic.range);
                        fix.edit.replace(document.uri, diagnostic.range, `${text}.toFloat()`);
                        actions.push(fix);
                    } else if (expected === 'Int' && found === 'Float') {
                        const fix = new vscode.CodeAction(
                            'Convert to Int with .toInt()',
                            vscode.CodeActionKind.QuickFix
                        );
                        fix.edit = new vscode.WorkspaceEdit();
                        const text = document.getText(diagnostic.range);
                        fix.edit.replace(document.uri, diagnostic.range, `${text}.toInt()`);
                        actions.push(fix);
                    }
                }
            }
            
            // Undefined symbol quick fixes
            if (diagnostic.message.includes('Undefined symbol')) {
                // Extract suggestions from related information
                if (diagnostic.relatedInformation) {
                    for (const info of diagnostic.relatedInformation) {
                        if (info.message.startsWith('Did you mean:')) {
                            const suggestion = info.message.substring('Did you mean:'.length).trim();
                            const fix = new vscode.CodeAction(
                                `Change to '${suggestion}'`,
                                vscode.CodeActionKind.QuickFix
                            );
                            fix.edit = new vscode.WorkspaceEdit();
                            fix.edit.replace(document.uri, diagnostic.range, suggestion);
                            actions.push(fix);
                        }
                    }
                }
                
                // Import quick fix
                const symbolName = document.getText(diagnostic.range);
                const importFix = new vscode.CodeAction(
                    `Import '${symbolName}'`,
                    vscode.CodeActionKind.QuickFix
                );
                importFix.command = {
                    title: 'Import symbol',
                    command: 'seen.importSymbol',
                    arguments: [document.uri, symbolName]
                };
                actions.push(importFix);
            }
            
            // Memory alignment quick fixes
            if (diagnostic.message.includes('Memory alignment')) {
                const reorderFix = new vscode.CodeAction(
                    'Reorder struct fields by alignment',
                    vscode.CodeActionKind.QuickFix
                );
                reorderFix.command = {
                    title: 'Reorder fields',
                    command: 'seen.reorderStructFields',
                    arguments: [document.uri, diagnostic.range]
                };
                actions.push(reorderFix);
            }
        }
        
        return actions;
    }
}

// Error lens feature - show errors inline with code
export class SeenErrorLens implements vscode.CodeLensProvider {
    public provideCodeLenses(
        document: vscode.TextDocument,
        token: vscode.CancellationToken
    ): vscode.CodeLens[] {
        const lenses: vscode.CodeLens[] = [];
        const diagnostics = vscode.languages.getDiagnostics(document.uri);
        
        // Group diagnostics by line
        const diagnosticsByLine = new Map<number, vscode.Diagnostic[]>();
        for (const diagnostic of diagnostics) {
            const line = diagnostic.range.start.line;
            if (!diagnosticsByLine.has(line)) {
                diagnosticsByLine.set(line, []);
            }
            diagnosticsByLine.get(line)!.push(diagnostic);
        }
        
        // Create code lenses for lines with multiple errors
        for (const [line, lineDiagnostics] of diagnosticsByLine) {
            if (lineDiagnostics.length > 1) {
                const range = new vscode.Range(line, 0, line, 0);
                const lens = new vscode.CodeLens(range, {
                    title: `${lineDiagnostics.length} issues on this line`,
                    command: 'seen.showLineErrors',
                    arguments: [document.uri, line]
                });
                lenses.push(lens);
            }
        }
        
        return lenses;
    }
}
