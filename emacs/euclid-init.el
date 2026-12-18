;;; euclid-init.el --- Packaged Euclid mode setup -*- lexical-binding: t; -*-

(add-to-list 'load-path
             (expand-file-name "../euclid"
                               (file-name-directory (or load-file-name buffer-file-name))))
(autoload 'euclid-mode "euclid-mode" "Major mode for Euclid source." t)
(add-to-list 'auto-mode-alist '("\\.euc\\'" . euclid-mode))

;;; euclid-init.el ends here
