;;; euclid-mode-tests.el --- Euclid editor regression tests -*- lexical-binding: t; -*-

(require 'ert)
(require 'cl-lib)
(require 'euclid-mode)

(defmacro euclid-test-with-buffer (source &rest body)
  "Run BODY in a temporary Euclid buffer containing SOURCE."
  (declare (indent 1) (debug t))
  `(with-temp-buffer
     (insert ,source)
     (euclid-mode)
     (syntax-propertize (point-max))
     ,@body))

(defun euclid-test-position (text)
  "Return the beginning of TEXT in the current buffer."
  (save-excursion
    (goto-char (point-min))
    (search-forward text)
    (- (point) (length text))))

(defun euclid-test-indent (source)
  "Return SOURCE indented as Euclid."
  (euclid-test-with-buffer source
    (indent-region (point-min) (point-max))
    (buffer-string)))

(ert-deftest euclid-mode-activation ()
  (with-temp-buffer
    (setq buffer-file-name "/tmp/example.euc")
    (set-auto-mode)
    (should (derived-mode-p 'euclid-mode 'prog-mode))
    (should (equal euclid-compiler "euclidc"))
    (should (equal compile-command "euclidc /tmp/example.euc"))
    (should (eq (key-binding (kbd "C-c C-c")) #'euclid-compile))
    (should (eq (key-binding (kbd "C-c C-k")) #'euclid-check))))

(ert-deftest euclid-mode-string-escapes ()
  (euclid-test-with-buffer "const s := 'Grüße $'quoted$' $$ { end }'\nvar x: Char\n"
    (should (nth 3 (syntax-ppss (euclid-test-position "quoted"))))
    (should-not (nth 4 (syntax-ppss (euclid-test-position "end"))))
    (should-not (nth 8 (syntax-ppss (euclid-test-position "var x"))))))

(ert-deftest euclid-mode-character-syntax ()
  (euclid-test-with-buffer "const a := $$' const b := ${ const c := $} const d := $( const e := $$123\nvar x: Char\n"
    (should-not (nth 8 (syntax-ppss (euclid-test-position "var x")))))
  (should (equal (euclid-test-indent "type Main = module\nconst c := $(\nvar x: Char\nend Main\n")
                 "type Main = module\n    const c := $(\n    var x: Char\nend Main\n")))

(ert-deftest euclid-mode-comments-do-not-nest ()
  (euclid-test-with-buffer "{ outer { inner $} var x: SignedInt\n"
    (should (nth 4 (syntax-ppss (euclid-test-position "inner"))))
    (should-not (nth 8 (syntax-ppss (euclid-test-position "var x"))))))

(ert-deftest euclid-mode-syntax-after-edit ()
  (euclid-test-with-buffer "const c := $$'\nvar x: Char\n"
    (goto-char (euclid-test-position "$$'"))
    (delete-char 3)
    (insert "'text'")
    (syntax-propertize (point-max))
    (should (nth 3 (syntax-ppss (euclid-test-position "text"))))
    (should-not (nth 8 (syntax-ppss (euclid-test-position "var x"))))))

(ert-deftest euclid-mode-font-lock-case-sensitive ()
  (euclid-test-with-buffer "if true then IF := 1 end if\n{ module fake }\nconst s := 'if'\n"
    (font-lock-ensure)
    (should (eq (get-text-property (euclid-test-position "if true") 'face)
                'font-lock-keyword-face))
    (should-not (eq (get-text-property (euclid-test-position "IF :=") 'face)
                    'font-lock-keyword-face))
    (should (eq (get-text-property (euclid-test-position "module fake") 'face)
                'font-lock-comment-face))
    (should (eq (get-text-property (euclid-test-position "if'") 'face)
                'font-lock-string-face))))

(defconst euclid-test-structured-source
  "type Main = module
var x: SignedInt
procedure P =
imports (var x)
begin
if x = 0 then
x := 1
elseif x = 1 then
loop
x := x + 1
exit
end loop
else
begin
x := 0
end
end if
end P
initially
begin
P
end start
end Main
")

(defconst euclid-test-structured-indented
  "type Main = module
    var x: SignedInt
    procedure P =
        imports (var x)
    begin
        if x = 0 then
            x := 1
        elseif x = 1 then
            loop
                x := x + 1
                exit
            end loop
        else
            begin
                x := 0
            end
        end if
    end P
    initially
    begin
        P
    end start
end Main
")

(ert-deftest euclid-mode-indent-without-semicolons ()
  (should (equal (euclid-test-indent euclid-test-structured-source)
                 euclid-test-structured-indented)))

(ert-deftest euclid-mode-indent-idempotent ()
  (should (equal (euclid-test-indent euclid-test-structured-indented)
                 euclid-test-structured-indented)))

(ert-deftest euclid-mode-indent-semicolons-optional ()
  (let ((source (replace-regexp-in-string "x := 1" "x := 1;"
                                           euclid-test-structured-source)))
    (should (equal (euclid-test-indent source)
                   (replace-regexp-in-string "x := 1" "x := 1;"
                                             euclid-test-structured-indented)))))

(ert-deftest euclid-mode-indent-record-variants ()
  (should
   (equal
    (euclid-test-indent "type R(tag: Boolean) = record\ncase tag of\ntrue =>\nvar x: SignedInt\nend true\nfalse =>\nvar c: Char\nend false\notherwise =>\nvar y: Boolean\nend case\nend R\n")
    "type R(tag: Boolean) = record\n    case tag of\n        true =>\n            var x: SignedInt\n        end true\n        false =>\n            var c: Char\n        end false\n        otherwise =>\n            var y: Boolean\n    end case\nend R\n")))

(ert-deftest euclid-mode-indent-parentheses ()
  (should (equal (euclid-test-indent "procedure P(a: SignedInt,\nb: Boolean) =\nbegin\nend P\n")
                 "procedure P(a: SignedInt,\n            b: Boolean) =\nbegin\nend P\n")))

(ert-deftest euclid-mode-indent-for-header-and-forward ()
  (should (equal (euclid-test-indent "type Main = module\nprocedure P = forward\nprocedure P =\nbegin\nfor i in 1 .. 3\nloop\nassert (i > 0)\nend loop\nend P\nend Main\n")
                 "type Main = module\n    procedure P = forward\n    procedure P =\n    begin\n        for i in 1 .. 3\n        loop\n            assert (i > 0)\n        end loop\n    end P\nend Main\n")))

(ert-deftest euclid-mode-indent-ignores-strings-and-comments ()
  (should (equal (euclid-test-indent "type Main = module\n{ if begin end }\nconst s := 'end if { loop }'\nconst c := $$'\nvar x: SignedInt\nend Main\n")
                 "type Main = module\n    { if begin end }\n    const s := 'end if { loop }'\n    const c := $$'\n    var x: SignedInt\nend Main\n")))

(ert-deftest euclid-mode-indent-preserves-multiline-string ()
  (should (equal (euclid-test-indent "type Main = module\nconst s := 'hello\n  world'\nend Main\n")
                 "type Main = module\n    const s := 'hello\n  world'\nend Main\n")))

(ert-deftest euclid-mode-indent-invalidates-checkpoint ()
  (euclid-test-with-buffer "type Main = module\nbegin\nx := 1\nend\nend Main\n"
    (indent-region (point-min) (point-max))
    (goto-char (euclid-test-position "begin"))
    (beginning-of-line)
    (delete-region (point) (line-beginning-position 2))
    (goto-char (euclid-test-position "x :="))
    (euclid-indent-line)
    (should (= (current-indentation) 4))))

(ert-deftest euclid-mode-imenu-skips-literals-and-comments ()
  (euclid-test-with-buffer "{ type Fake = record end Fake }\ntype Main = module\nconst s := 'function Phantom'\nfunction Read returns r: SignedInt = begin return (21) end Read\nend Main\n"
    (let ((index (euclid-imenu-create-index)))
      (should (equal (mapcar #'car (cdr (assoc "Types" index))) '("Main")))
      (should (equal (mapcar #'car (cdr (assoc "Routines" index))) '("Read"))))))

(ert-deftest euclid-mode-indent-offset-change ()
  (euclid-test-with-buffer "type Main = module\nbegin\nx := 1\nend\nend Main\n"
    (goto-char (euclid-test-position "x :="))
    (euclid-indent-line)
    (should (= (current-indentation) 8))
    (setq-local euclid-indent-offset 2)
    (euclid-indent-line)
    (should (= (current-indentation) 4))))

(ert-deftest euclid-mode-indent-after-widening ()
  (euclid-test-with-buffer "type Main = module\nvar x: SignedInt\nend Main\n"
    (goto-char (euclid-test-position "var x"))
    (let ((start (point)))
      (save-restriction
        (narrow-to-region start (point-max))
        (euclid--state-at start)))
    (euclid-indent-line)
    (should (= (current-indentation) 4))))

(ert-deftest euclid-mode-completion ()
  (euclid-test-with-buffer "init"
    (goto-char (point-max))
    (let ((completion (euclid-completion-at-point)))
      (should (member "initially" (nth 2 completion)))
      (should (= (car completion) 1))
      (should (= (nth 1 completion) 5))))
  (euclid-test-with-buffer "{ init }"
    (goto-char (+ 4 (euclid-test-position "init")))
    (should-not (euclid-completion-at-point))))

(ert-deftest euclid-mode-compile-path-and-options ()
  (euclid-test-with-buffer "type Main = module end Main"
    (setq buffer-file-name "/tmp/a path/quoted 'name'.euc")
    (let ((euclid-compiler "euclidc")
          (euclid-compile-options '("--main" "Runner"))
          command saved)
      (cl-letf (((symbol-function 'compile) (lambda (text &rest _) (setq command text)))
                ((symbol-function 'save-buffer) (lambda (&rest _) (setq saved t))))
        (euclid-compile t))
      (should saved)
      (should (equal command
                     (mapconcat #'shell-quote-argument
                                (list "euclidc" "--main" "Runner" "-O" buffer-file-name) " "))))))

(ert-deftest euclid-mode-check-is-syntax-only ()
  (euclid-test-with-buffer "type Main = module end Main"
    (setq buffer-file-name "/tmp/program.euc")
    (let ((euclid-compile-options '("--main" "Runner" "--no-checks")) command)
      (cl-letf (((symbol-function 'compile) (lambda (text &rest _) (setq command text)))
                ((symbol-function 'save-buffer) (lambda (&rest _) nil)))
        (euclid-check))
      (should (equal command "euclidc --check-syntax /tmp/program.euc")))))

(ert-deftest euclid-mode-compile-requires-a-file ()
  (euclid-test-with-buffer ""
    (should-error (euclid-compile) :type 'user-error)))

(ert-deftest euclid-mode-closing-name-faces ()
  (euclid-test-with-buffer
      "type Main = module\ntype Item = record end Item\nfunction Read returns r: SignedInt = begin return (1) end Read\nprocedure Change = begin end { note } Change\ninitially begin end start\nend Main\n"
    (font-lock-ensure)
    (dolist (item '(("end Item" . font-lock-type-face)
                    ("end Read" . font-lock-function-name-face)
                    ("end { note } Change" . font-lock-function-name-face)
                    ("end Main" . font-lock-type-face)
                    ("end start" . font-lock-keyword-face)))
      (let ((position (+ (euclid-test-position (car item)) (length (car item)) -1)))
        (should (eq (get-text-property position 'face) (cdr item)))))))

(ert-deftest euclid-mode-closing-names-ignore-literals-and-keywords ()
  (euclid-test-with-buffer
      "type Main = module\n{ end Main }\nconst text := 'end Main'\ncase true of true => end true false => end false end case\nif true then end if\nend Main\n"
    (font-lock-ensure)
    (should (eq (get-text-property (+ (euclid-test-position "{ end Main") 6) 'face)
                'font-lock-comment-face))
    (should (eq (get-text-property (+ (euclid-test-position "'end Main") 5) 'face)
                'font-lock-string-face))
    (should (eq (get-text-property (+ (euclid-test-position "end true") 4) 'face)
                'font-lock-constant-face))
    (should (eq (get-text-property (+ (euclid-test-position "end if") 4) 'face)
                'font-lock-keyword-face))))

(ert-deftest euclid-mode-fibonacci-indentation ()
  (let ((source "type Main = module\n\n    imports (var IO)\n\n    function fib(n: Integer) returns result: SignedInt =\n        imports (fib)\n    begin\n        if n = 0 then\n            return (0)\n        else\n            if n = 1 then\n                return (1)\n            else\n                return (fib(n-1) + fib(n-2))\n            end if\n        end if\n    end fib\n\n    initially\n        imports (fib, var IO)\n    begin\n        var n: SignedInt := 42\n        var f: SignedInt := fib(n)\n        IO.WriteLn('fib(', n, ')=', f)\n    end start\n\nend Main\n"))
    ;; Empty-line whitespace is immaterial; all nonempty lines must retain
    ;; the structure of the user's reference program.
    (should (equal (replace-regexp-in-string "^[ \t]+$" "" (euclid-test-indent source)) source))))

(provide 'euclid-mode-tests)
;;; euclid-mode-tests.el ends here
