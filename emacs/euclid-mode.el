;;; euclid-mode.el --- Editing Euclid programs -*- lexical-binding: t; -*-

;; Version: 1.0.0
;; Package-Requires: ((emacs "27.1"))
;; Keywords: languages

;;; Commentary:

;; A standalone major mode for the historical Euclid language and euclidc.
;; Recognizes the compiler's case-sensitive keywords, brace comments,
;; dollar escapes, and .euc files.  Indentation follows structural tokens,
;; independently of optional semicolons.  It deliberately remains useful
;; while a program is incomplete, rather than requiring a successful parse.
;;
;; Add this directory to `load-path' and (require 'euclid-mode).
;; C-c C-c compiles the current file; a prefix argument enables -O.
;; C-c C-k performs the compiler's syntax-only check.  The compiler defaults
;; to euclidc on PATH.  Standard compilation navigation handles diagnostics.

;;; Code:

(require 'cl-lib)
(require 'compile)
(require 'elec-pair)
(require 'imenu)

(defgroup euclid nil
  "Editing and compiling Euclid programs."
  :group 'languages)

(defcustom euclid-indent-offset 4
  "Number of spaces per Euclid indentation level."
  :type 'natnum
  :safe #'natnump
  :group 'euclid)

(defcustom euclid-compiler "euclidc"
  "Euclid compiler executable name or path.
The default command euclidc is resolved through PATH."
  :type 'string
  :group 'euclid)

(defcustom euclid-compile-options nil
  "Arguments passed to `euclid-compiler' when compiling.
Each list element is one argument.  Syntax checks do not use these options."
  :type '(repeat string)
  :group 'euclid)

(defconst euclid--keywords
  '("abstraction" "aligned" "all" "and" "any" "array" "assert" "at"
    "begin" "bind" "bits" "bound" "case" "checkable" "checked" "code"
    "collection" "const" "converter" "counted" "decreasing" "default"
    "dependent" "div" "else" "elseif" "end" "exit" "exports" "finally"
    "for" "forward" "from" "function" "if" "imports" "in" "include"
    "initially" "inline" "invariant" "loop" "machine" "mod" "module"
    "not" "of" "or" "otherwise" "packed" "parameter" "pervasive"
    "post" "pre" "procedure" "readonly" "record" "return" "returns"
    "set" "then" "thus" "to" "type" "unknown" "var" "when" "with" "xor"))

(defconst euclid--types
  '("Boolean" "Integer" "Char" "StorageUnit" "AddressType"
    "SignedInt" "UnsignedInt" "String" "StringIndex" "Real"))

(defconst euclid--builtins
  '("IO" "RealMath" "TextFile" "BinaryFile" "Status"
    "Read" "ReadLn" "Write" "WriteLn" "Eof" "Eoln" "Close" "Flush"
    "OpenRead" "OpenWrite" "OpenAppend" "IsOpen" "ReadLine" "WriteText"
    "WriteField" "ReadByte" "WriteByte" "ReadBytes" "WriteBytes"
    "Abs" "Odd" "Chr" "Succ" "Pred" "Ord" "Val" "Min" "Max" "New" "Free"
    "IndexType" "ComponentType" "ObjectType" "BaseType" "itsTag" "refCount" "first" "last"
    "size" "sizeInBits" "alignment" "length"))

(defconst euclid--identifier "[A-Za-z][A-Za-z0-9_]*")
(defconst euclid--declaration-regexp
  (concat "\\_<\\(type\\|procedure\\|function\\|converter\\)\\_>"
          "[ \t\n]+\\(" euclid--identifier "\\)\\_>"))
(defconst euclid--character-regexp
  "\\$\\(?:\\$\\(?:[0-9]\\{3\\}\\|[STN$']\\)\\|[^\n]\\)")
(defconst euclid--token-regexp
  (concat "\\_<" euclid--identifier "\\_>\\|"
          "[0-9][A-Za-z0-9#]*\\|=>\\|[()]"))

(defvar euclid-mode-syntax-table
  (let ((table (make-syntax-table)))
    (modify-syntax-entry ?_ "w" table)
    (modify-syntax-entry ?\' "\"" table)
    (modify-syntax-entry ?\" "." table)
    (modify-syntax-entry ?$ "\\" table)
    (modify-syntax-entry ?{ "<" table)
    (modify-syntax-entry ?} ">" table)
    table)
  "Syntax table for `euclid-mode'.")

(defun euclid--syntax-propertize (start end)
  "Mark character literals between START and END as punctuation.
In strings, dollar retains its escape syntax.  Outside strings, a complete
character literal must not introduce a quote, comment, or parenthesis."
  (save-excursion
    (goto-char start)
    (while (re-search-forward euclid--character-regexp end t)
      (let ((beginning (match-beginning 0)) (finish (match-end 0)))
        (unless (nth 8 (save-excursion (syntax-ppss beginning)))
          (put-text-property beginning finish 'syntax-table
                             (string-to-syntax ".")))))))

(defun euclid--match-closing-name (limit)
  "Find a named end before LIMIT, allowing comments before its name."
  (let (found)
    (while (and (not found) (re-search-forward "\\_<end\\_>" limit t))
      (unless (nth 8 (save-excursion (syntax-ppss (match-beginning 0))))
        (forward-comment (point-max))
        (when (> (point) limit) (goto-char limit))
        (when (and (< (point) limit) (looking-at euclid--identifier)
                   (<= (match-end 0) limit)
                   (not (member (match-string-no-properties 0) euclid--keywords)))
          (let ((beginning (match-beginning 0)) (finish (match-end 0)))
            (goto-char finish)
            (set-match-data (list beginning finish beginning finish))
            (setq found t)))))
    found))

(defun euclid--closing-name-face ()
  "Use the declaration's face for the matched closing name.
Unmatched case labels remain constants; action closing names are keywords."
  (let ((name (match-string-no-properties 1))
        (position (match-beginning 1)) face)
    (cond
     ((member name '("start" "finish")) 'font-lock-keyword-face)
     ((member name '("true" "false")) 'font-lock-constant-face)
     (t
      (save-excursion
        (save-match-data
          (goto-char position)
          (while (and (not face) (re-search-backward euclid--declaration-regexp nil t))
            (let ((kind (match-string-no-properties 1))
                  (declaration-name (match-string-no-properties 2))
                  (start (match-beginning 0)))
              (when (and (equal name declaration-name)
                         (not (nth 8 (save-excursion (syntax-ppss start)))))
                (setq face (if (equal kind "type")
                               'font-lock-type-face 'font-lock-function-name-face)))))))
      (or face 'font-lock-constant-face)))))

(defconst euclid-font-lock-keywords
  `((,euclid--character-regexp . font-lock-constant-face)
    (,euclid--declaration-regexp
     (2 (if (equal (match-string-no-properties 1) "type")
            'font-lock-type-face 'font-lock-function-name-face)))
    (euclid--match-closing-name (1 (euclid--closing-name-face)))
    (,(regexp-opt euclid--keywords 'symbols) . font-lock-keyword-face)
    (,(regexp-opt euclid--types 'symbols) . font-lock-type-face)
    (,(regexp-opt '("true" "false") 'symbols) . font-lock-constant-face)
    (,(regexp-opt euclid--builtins 'symbols) . font-lock-builtin-face)
    ("\\_<[0-9][0-9A-F]*\\(?:#16\\|#8\\)?\\_>"
     . font-lock-constant-face)
    ("\\_<[0-9]+\\(?:\\.[0-9]+\\)?\\(?:[eE][+-]?[0-9]+\\)?\\_>"
     . font-lock-constant-face)
    (,(concat "\\_<\\(var\\|const\\)\\_>[ \t]+\\("
              euclid--identifier "\\)")
     (2 (if (equal (match-string-no-properties 1) "const")
            'font-lock-constant-face 'font-lock-variable-name-face))))
  "Font-lock rules for Euclid.")

;; Frames are immutable (KIND INDENT PHASE) lists.  A single forward
;; checkpoint makes region indentation linear without maintaining a parser.
(cl-defstruct (euclid--state (:constructor euclid--make-state))
  stack type-indent suffix)
(defvar-local euclid--scan-position nil)
(defvar-local euclid--scan-state nil)
(defvar-local euclid--scan-offset nil)
(defvar-local euclid--scan-minimum nil)

(defun euclid--reset-scan (&rest _ignored)
  "Discard the indentation checkpoint."
  (setq euclid--scan-position nil euclid--scan-state nil))

(defun euclid--after-change (beginning _end _old-length)
  "Invalidate cached state if an edit at BEGINNING precedes it."
  (when (and euclid--scan-position (< beginning euclid--scan-position))
    (euclid--reset-scan)))

(defun euclid--body-indent (state)
  "Return the content indentation of STATE."
  (let ((frame (car (euclid--state-stack state))))
    (if frame
        (+ (nth 1 frame) (if (eq (car frame) 'paren) 1 euclid-indent-offset))
      0)))

(defun euclid--frame (state kind)
  "Return the innermost KIND frame in STATE."
  (cl-find kind (euclid--state-stack state) :key #'car))

(defun euclid--following-word ()
  "Return the word following point, skipping whitespace and comments."
  (save-excursion
    (forward-comment (point-max))
    (when (looking-at (concat "\\(" euclid--identifier "\\)\\_>"))
      (match-string-no-properties 1))))

(defun euclid--step (state token column)
  "Advance STATE for TOKEN at COLUMN."
  (let* ((stack (euclid--state-stack state))
         (frame (car stack))
         (kind (car frame))
         (base (euclid--body-indent state)))
    (if (euclid--state-suffix state)
        (progn
          (setf (euclid--state-suffix state) nil)
          ;; Only structural closing words need skipping.  Closing names
          ;; and case literals are otherwise ordinary, inert tokens.
          (unless (member token '("if" "loop" "case" "module" "record"))
            (euclid--step state token column)
            (setq stack (euclid--state-stack state))))
      (pcase token
        ("(" (push (list 'paren column nil) stack))
        (")" (when (eq kind 'paren) (pop stack)))
        ("type" (setf (euclid--state-type-indent state) base))
        ((or "module" "record")
         (push (list (intern token) (or (euclid--state-type-indent state) base) nil)
               stack)
         (setf (euclid--state-type-indent state) nil))
        ((or "procedure" "function")
         (when (euclid--following-word)
           (push (list 'routine base 'header) stack))
         (setf (euclid--state-type-indent state) nil))
        ((or "initially" "finally")
         (push (list 'action base 'header) stack)
         (setf (euclid--state-type-indent state) nil))
        ((or "var" "const" "converter")
         (setf (euclid--state-type-indent state) nil))
        ("forward"
         (when (and (eq kind 'routine) (eq (nth 2 frame) 'header)) (pop stack))
         (setf (euclid--state-type-indent state) nil))
        ((or "begin" "code")
         (if (and (memq kind '(routine action)) (eq (nth 2 frame) 'header))
             (setq stack (cons (list kind (nth 1 frame) 'body) (cdr stack)))
           (push (list 'block base nil) stack)))
        ((or "if" "case" "for") (push (list (intern token) base 'header) stack))
        ("loop"
         (if (eq kind 'for)
             (setq stack (cons (list 'loop (nth 1 frame) 'body) (cdr stack)))
           (push (list 'loop base 'body) stack)))
        ((or "then" "of")
         (when (memq kind '(if case))
           (setq stack (cons (list kind (nth 1 frame) 'body) (cdr stack)))))
        ("=>"
         (let ((parent (euclid--frame state 'case)))
           (when parent
             (push (list 'arm (+ (nth 1 parent) euclid-indent-offset) nil) stack))))
        ("end"
         (let ((closing (euclid--following-word)))
           (when stack
             (pop stack)
             (when (and (eq kind 'arm) (equal closing "case")
                        (eq (caar stack) 'case))
               (pop stack)
               (setq kind 'case))
             (when (and (memq kind '(if loop case module record))
                        (equal closing (symbol-name kind)))
               (setf (euclid--state-suffix state) t)))))))
    (setf (euclid--state-stack state) stack)))

(defun euclid--state-at (position)
  "Return structural state immediately before POSITION."
  (when (or (null euclid--scan-position) (> euclid--scan-position position)
            (not (eql euclid--scan-offset euclid-indent-offset))
            (not (eql euclid--scan-minimum (point-min))))
    (setq euclid--scan-position (point-min)
          euclid--scan-state (euclid--make-state)
          euclid--scan-offset euclid-indent-offset
          euclid--scan-minimum (point-min)))
  (let ((state (copy-euclid--state euclid--scan-state)) (case-fold-search nil))
    (save-excursion
      (goto-char euclid--scan-position)
      (while (re-search-forward euclid--token-regexp position t)
        (let* ((beginning (match-beginning 0))
               (token (match-string-no-properties 0))
               (finish (match-end 0)))
          (unless (or (get-text-property beginning 'syntax-table)
                      (nth 8 (save-excursion (syntax-ppss beginning))))
            (let ((column (save-excursion (goto-char beginning) (current-column))))
              (goto-char finish)
              (euclid--step state token column)))))
      (setq euclid--scan-position position euclid--scan-state state))
    state))

(defun euclid--indentation ()
  "Calculate indentation for the current line."
  (let* ((beginning (line-beginning-position))
         (syntax (syntax-ppss beginning)))
    (cond
     ((nth 3 syntax) (current-indentation))
     ((nth 4 syntax)
      (let ((column (save-excursion (goto-char (nth 8 syntax)) (current-column))))
        (+ column (if (looking-at-p "[ \t]*}") 0 1))))
     (t
      (let* ((state (euclid--state-at beginning))
             (frame (car (euclid--state-stack state)))
             (word (save-excursion (back-to-indentation)
                                  (when (looking-at euclid--identifier)
                                    (match-string-no-properties 0)))))
        (cond
         ((and (looking-at-p "[ \t]*)") (eq (car frame) 'paren)) (nth 1 frame))
         ((equal word "end")
          (let ((closing (save-excursion (back-to-indentation) (forward-word 1)
                                        (euclid--following-word))))
            (if (and (eq (car frame) 'arm) (equal closing "case"))
                (nth 1 (euclid--frame state 'case))
              (or (nth 1 frame) 0))))
         ((member word '("else" "elseif"))
          (or (nth 1 (euclid--frame state 'if)) 0))
         ((equal word "otherwise")
          (+ (or (nth 1 (euclid--frame state 'case)) 0) euclid-indent-offset))
         ((and (member word '("begin" "code" "loop"))
               (eq (nth 2 frame) 'header)
               (memq (car frame) '(routine action for))) (nth 1 frame))
         (t (euclid--body-indent state))))))))

(defun euclid-indent-line ()
  "Indent the current Euclid line, preserving point within its text."
  (interactive)
  (let ((offset (- (current-column) (current-indentation)))
        (indentation (save-excursion (beginning-of-line) (euclid--indentation))))
    (indent-line-to (max 0 indentation))
    (when (> offset 0) (move-to-column (+ indentation offset)))))

(defun euclid-imenu-create-index ()
  "Index Euclid type, routine, and converter declarations."
  (let ((case-fold-search nil) types routines converters)
    (save-excursion
      (goto-char (point-min))
      (while (re-search-forward euclid--declaration-regexp nil t)
        (let ((kind (match-string-no-properties 1))
              (name (match-string-no-properties 2))
              (position (match-beginning 0)))
          (unless (nth 8 (save-excursion (syntax-ppss position)))
            (pcase kind
              ("type" (push (cons name position) types))
              ("converter" (push (cons name position) converters))
              (_ (push (cons name position) routines)))))))
    (delq nil (list (when types (cons "Types" (nreverse types)))
                    (when routines (cons "Routines" (nreverse routines)))
                    (when converters (cons "Converters" (nreverse converters)))))))

(defconst euclid--completions
  (append euclid--keywords euclid--types '("true" "false") euclid--builtins))

(defun euclid-completion-at-point ()
  "Complete Euclid keywords and predefined names at point."
  (unless (nth 8 (syntax-ppss))
    (let ((bounds (bounds-of-thing-at-point 'symbol)))
      (when bounds (list (car bounds) (cdr bounds) euclid--completions :exclusive 'no)))))

(defun euclid--command (options)
  "Build a shell command for the current file using OPTIONS."
  (unless buffer-file-name (user-error "This buffer does not visit a file"))
  (mapconcat #'shell-quote-argument
             (append (list euclid-compiler) options (list buffer-file-name)) " "))

(defun euclid-compile (&optional optimize)
  "Save and compile the current Euclid file to an executable.
With prefix argument OPTIMIZE, add the compiler's -O option."
  (interactive "P")
  (let ((command (euclid--command
                  (append euclid-compile-options (when optimize '("-O"))))))
    (save-buffer)
    (compile command)))

(defun euclid-check ()
  "Save and syntax-check the current Euclid file with euclidc --check-syntax."
  (interactive)
  (let ((command (euclid--command '("--check-syntax"))))
    (save-buffer)
    (compile command)))

(defvar euclid-mode-map
  (let ((map (make-sparse-keymap)))
    (define-key map (kbd "C-c C-c") #'euclid-compile)
    (define-key map (kbd "C-c C-k") #'euclid-check)
    map)
  "Keymap for `euclid-mode'.")

;;;###autoload
(define-derived-mode euclid-mode prog-mode "Euclid"
  "Major mode for editing case-sensitive Euclid source.
Indentation uses structural keywords, not semicolon separators."
  :syntax-table euclid-mode-syntax-table
  (setq-local font-lock-defaults '(euclid-font-lock-keywords nil nil))
  (setq-local syntax-propertize-function #'euclid--syntax-propertize)
  (add-hook 'syntax-propertize-extend-region-functions
            #'syntax-propertize-wholelines nil t)
  (setq-local indent-line-function #'euclid-indent-line)
  (setq-local indent-tabs-mode nil)
  (setq-local tab-always-indent 'complete)
  (setq-local comment-start "{ ")
  (setq-local comment-end " }")
  (setq-local comment-start-skip "{[ \t]*")
  (setq-local comment-use-syntax t)
  (setq-local comment-multi-line t)
  (setq-local imenu-create-index-function #'euclid-imenu-create-index)
  (setq-local electric-indent-chars '(?\n ?\; ?\)))
  (setq-local electric-pair-pairs (append '((?\' . ?\') (?{ . ?})) electric-pair-pairs))
  (add-hook 'completion-at-point-functions #'euclid-completion-at-point nil t)
  (add-hook 'after-change-functions #'euclid--after-change nil t)
  (add-hook 'change-major-mode-hook #'euclid--reset-scan nil t)
  (when buffer-file-name
    (setq-local compile-command (euclid--command euclid-compile-options))))

;;;###autoload
(add-to-list 'auto-mode-alist '("\\.euc\\'" . euclid-mode))

(provide 'euclid-mode)
;;; euclid-mode.el ends here
