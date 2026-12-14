// SofiaScript in Monaco: the language settings, the colours, and two tokenizers to choose from.
//
//   textmate  the TextMate grammar (grammar/sofia.tmLanguage.json) as it is, run by
//             vscode-textmate with the Oniguruma regular expressions (WebAssembly)
//   monarch   the same rules written again for Monaco's own tokenizer (no WebAssembly)
//
// Both give the grammar's scope names (keyword.control.sofia, ...), so one colour theme serves both, and the
// self-test compares them character by character (전용IDE제작계획.md 1단계).
/* global window, fetch */
'use strict';

(function () {
  // ---------------------------------------------------------------- the colours

  // scope prefix -> colour (the dark theme of VS Code, Dark+). The longest prefix of a token's scope wins.
  const COLOURS = {
    'comment': '6A9955',
    'string': 'CE9178',
    'constant.character.escape': 'D7BA7D',
    'constant.numeric': 'B5CEA8',
    'constant.language': '569CD6',
    'keyword': 'C586C0',
    'keyword.operator': 'D4D4D4',
    'keyword.operator.logical': '569CD6',
    'keyword.operator.rest': '569CD6',
    'storage.type': '569CD6',
    'entity.name.function': 'DCDCAA',
    'support.function': 'DCDCAA',
    'support.class': '4EC9B0',
    'support.variable': '9CDCFE',
    'entity.name.type': '4EC9B0',
    'entity.other.inherited-class': '4EC9B0',
    'entity.name.namespace': '4EC9B0',
    'variable.language': '569CD6',
    'invalid': 'F44747',
    'punctuation.section.interpolation': '569CD6',
    'punctuation.separator.method': 'D4D4D4',
    'meta.embedded': 'D4D4D4',
  };

  // The colour class of a token type: the longest prefix in COLOURS ('' for the plain colour).
  function classOf(type) {
    const parts = (type || '').split('.');
    for (let n = parts.length; n > 0; n--) {
      const p = parts.slice(0, n).join('.');
      if (Object.prototype.hasOwnProperty.call(COLOURS, p)) {
        return p;
      }
    }
    return '';
  }

  // The colour a token type is drawn in ('D4D4D4', the plain colour, when no prefix has one).
  function colourOf(type) {
    const c = classOf(type);
    return c ? COLOURS[c] : 'D4D4D4';
  }

  function defineTheme(monaco) {
    monaco.editor.defineTheme('sofia-dark', {
      base: 'vs-dark',
      inherit: true,
      rules: Object.entries(COLOURS).map(([token, foreground]) => ({ token, foreground })),
      colors: {},
    });
  }

  // ---------------------------------------------------------------- the language settings

  // grammar/language-configuration.json for Monaco (the patterns are strings there)
  function languageConfiguration(json) {
    const conf = JSON.parse(JSON.stringify(json));
    if (conf.indentationRules) {
      conf.indentationRules = {
        increaseIndentPattern: new RegExp(json.indentationRules.increaseIndentPattern),
        decreaseIndentPattern: new RegExp(json.indentationRules.decreaseIndentPattern),
      };
    }
    if (conf.wordPattern) {
      conf.wordPattern = new RegExp(json.wordPattern);
    }
    return conf;
  }

  // ---------------------------------------------------------------- TextMate

  class TMState {
    constructor(ruleStack) {
      this.ruleStack = ruleStack;
    }

    clone() {
      return new TMState(this.ruleStack);
    }

    equals(other) {
      return other instanceof TMState && (other.ruleStack === this.ruleStack || other.ruleStack.equals(this.ruleStack));
    }
  }

  // A tokens provider running the grammar. Each token's type is its innermost scope.
  async function textmateProvider(vsctm, onig, grammarText, wasmUrl) {
    const wasm = await (await fetch(wasmUrl)).arrayBuffer();
    await onig.loadWASM(wasm);
    const registry = new vsctm.Registry({
      onigLib: Promise.resolve({
        createOnigScanner: (patterns) => new onig.OnigScanner(patterns),
        createOnigString: (s) => new onig.OnigString(s),
      }),
      loadGrammar: async (scope) => (scope === 'source.sofia' ? vsctm.parseRawGrammar(grammarText, 'sofia.tmLanguage.json') : null),
    });
    const grammar = await registry.loadGrammar('source.sofia');
    return {
      getInitialState: () => new TMState(vsctm.INITIAL),
      tokenize(line, state) {
        const r = grammar.tokenizeLine(line, state.ruleStack);
        return {
          tokens: r.tokens.map((t) => ({ startIndex: t.startIndex, scopes: t.scopes[t.scopes.length - 1] })),
          endState: new TMState(r.ruleStack),
        };
      },
    };
  }

  // ---------------------------------------------------------------- Monarch

  const word = (list) => list;
  const KEYWORD_CASES = {
    '@control': 'keyword.control',
    '@storage': 'storage.type',
    'import': 'keyword.control.import',
    '@logical': 'keyword.operator.logical',
    '@constants': 'constant.language',
    '@selfs': 'variable.language.self',
  };
  const popping = (cases, last) => {
    const out = {};
    for (const [k, v] of Object.entries(cases)) {
      out[k] = { token: v, next: '@pop' };
    }
    out['@default'] = { token: last, next: '@pop' };
    return out;
  };

  const MONARCH = {
    defaultToken: '',
    tokenPostfix: '.sofia',
    control: word(['if', 'then', 'elseif', 'else', 'end', 'for', 'in', 'while', 'do', 'break', 'continue', 'return']),
    storage: word(['let', 'const', 'func', 'class']),
    logical: word(['and', 'or', 'not']),
    constants: word(['true', 'false', 'nil']),
    selfs: word(['self', 'super']),
    builtins: word(['print', 'type', 'len', 'toStr', 'toNum', 'isSame', 'isObj', 'unpack', 'error', 'assert', 'pcall', 'traceback', 'here']),
    modules: word(['math', 'str', 'list', 'dict', 'os', 'json', 'bit', 'file']),
    tokenizer: {
      root: [
        { include: '@comments' },
        [/^(\s*)(import)(?![\w])/, ['', { token: 'keyword.control.import', next: '@importName' }]],
        [/(func)(\s+)([A-Za-z_]\w*)(?=\s*\()/, ['storage.type.function', '', 'entity.name.function']],
        [/(class)(\s+)([A-Za-z_]\w*)(\s*\(\s*)([A-Za-z_][\w.]*)(\s*\))/,
          ['storage.type.class', '', 'entity.name.type.class', '', 'entity.other.inherited-class', '']],
        [/(class)(\s+)([A-Za-z_]\w*)/, ['storage.type.class', '', 'entity.name.type.class']],
        [/(as)(\s+)([A-Za-z_]\w*)/, ['keyword.control.import', '', 'entity.name.namespace']],
        { include: '@expression' },
      ],
      importName: [
        [/\s*\.?[A-Za-z_][\w.]*/, { token: 'entity.name.namespace', next: '@pop' }],
        [/./, { token: '@rematch', next: '@pop' }],
      ],
      comments: [
        [/--\[\[/, { token: 'comment.block', next: '@blockComment' }],
        [/--.*$/, 'comment.line.double-dash'],
      ],
      blockComment: [
        [/\]\]/, { token: 'comment.block', next: '@pop' }],
        [/[^\]]+/, 'comment.block'],
        [/\]/, 'comment.block'],
      ],
      expression: [
        { include: '@comments' },
        // strings
        [/'/, { token: 'string.quoted.single', next: '@single' }],
        [/"/, { token: 'string.quoted.double', next: '@double' }],
        [/\[\[/, { token: 'string.quoted.other.multiline', next: '@multiline' }],
        [/`/, 'invalid.illegal.backtick'],
        // numbers
        [/0[xX][0-9A-Fa-f]+(?![\w])/, 'constant.numeric.hex'],
        [/(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?(?![\w])/, 'constant.numeric.decimal'],
        [/\d+\w*/, ''],
        // a rest parameter ...nums, then a member: no builtin, module or global after . and :
        [/\.\.\.(?=[A-Za-z_])/, 'keyword.operator.rest'],
        [/(:)(\s*)([A-Za-z_]\w*)(?=\s*\()/, ['punctuation.separator.method', '', 'support.function.type-function']],
        [/[.:](?=\s*[A-Za-z_])/, { token: '', next: '@member' }],
        // names
        [/[A-Za-z_]\w*(?=\s*\()/, { cases: Object.assign({}, KEYWORD_CASES, { '@builtins': 'support.function.builtin', 'global': 'support.variable.global', '@default': 'entity.name.function.call' }) }],
        [/[A-Za-z_]\w*(?=\s*\.)/, { cases: Object.assign({}, KEYWORD_CASES, { '@modules': 'support.class.module', 'global': 'support.variable.global', '@default': 'identifier' }) }],
        [/[A-Za-z_]\w*/, { cases: Object.assign({}, KEYWORD_CASES, { 'global': 'support.variable.global', '@default': 'identifier' }) }],
        // operators
        [/\+=|-=|\*=|\/\/=|\/=|%=/, 'keyword.operator.assignment.compound'],
        [/==|~=|<=|>=|<|>/, 'keyword.operator.comparison'],
        [/\/\/|\+|-|\*|\/|%/, 'keyword.operator.arithmetic'],
        [/=/, 'keyword.operator.assignment'],
      ],
      member: [
        [/\s+/, ''],
        [/[A-Za-z_]\w*(?=\s*\()/, { cases: popping(KEYWORD_CASES, 'entity.name.function.call') }],
        [/[A-Za-z_]\w*/, { cases: popping(KEYWORD_CASES, 'identifier') }],
        [/./, { token: '@rematch', next: '@pop' }],
      ],
      single: [
        { include: '@escapes' },
        [/\{/, { token: 'punctuation.section.interpolation.begin', next: '@interpolation' }],
        [/\}/, 'invalid.illegal.brace'],
        [/[^\\'{}]+/, 'string.quoted.single'],
        [/'/, { token: 'string.quoted.single', next: '@pop' }],
      ],
      double: [
        { include: '@escapes' },
        [/\{/, { token: 'punctuation.section.interpolation.begin', next: '@interpolation' }],
        [/\}/, 'invalid.illegal.brace'],
        [/[^\\"{}]+/, 'string.quoted.double'],
        [/"/, { token: 'string.quoted.double', next: '@pop' }],
      ],
      escapes: [
        [/\\(u\{[0-9A-Fa-f]+\}|[ntrabfv\\'"{}]|$)/, 'constant.character.escape'],
        [/\\./, 'invalid.illegal.escape'],
      ],
      multiline: [
        [/\]\]/, { token: 'string.quoted.other.multiline', next: '@pop' }],
        [/[^\]]+/, 'string.quoted.other.multiline'],
        [/\]/, 'string.quoted.other.multiline'],
      ],
      interpolation: [
        [/\{/, { token: 'meta.embedded', next: '@braces' }],
        [/\}/, { token: 'punctuation.section.interpolation.end', next: '@pop' }],
        { include: '@expression' },
      ],
      braces: [
        [/\{/, { token: 'meta.embedded', next: '@braces' }],
        [/\}/, { token: 'meta.embedded', next: '@pop' }],
        { include: '@expression' },
      ],
    },
  };

  // ---------------------------------------------------------------- registering

  // Registers 'sofia' (with the tokenizer asked for) and, for the comparison, 'sofia-textmate' and
  // 'sofia-monarch'. Returns { grammar: the one 'sofia' uses }.
  async function register(monaco, { vsctm, onig, grammarText, configJson, wasmUrl, grammar }) {
    defineTheme(monaco);
    const conf = languageConfiguration(configJson);
    for (const id of ['sofia', 'sofia-textmate', 'sofia-monarch']) {
      monaco.languages.register({ id, extensions: id === 'sofia' ? ['.sf'] : [], aliases: id === 'sofia' ? ['SofiaScript', 'Sofia'] : [] });
      monaco.languages.setLanguageConfiguration(id, conf);
    }
    let tm = null;
    const t0 = performance.now();
    try {
      tm = await textmateProvider(vsctm, onig, grammarText, wasmUrl);
      monaco.languages.setTokensProvider('sofia-textmate', tm);
    } catch (e) {
      console.error('TextMate grammar did not load', e);
    }
    monaco.languages.setMonarchTokensProvider('sofia-monarch', MONARCH);
    let used = grammar === 'monarch' || !tm ? 'monarch' : 'textmate';
    if (used === 'textmate') {
      monaco.languages.setTokensProvider('sofia', tm);
    } else {
      monaco.languages.setMonarchTokensProvider('sofia', MONARCH);
    }
    return { grammar: used, textmateLoaded: !!tm, textmateMs: Math.round(performance.now() - t0) };
  }

  window.SofiaLanguage = { register, classOf, colourOf, COLOURS, MONARCH };
})();
