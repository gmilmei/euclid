# Local source packaging. Set URL and a public Source0 URL when the project
# has a published upstream location; this spec does not invent one.
%bcond_without emacs

Name:           euclid
Version:        1.0.0
Release:        1%{?dist}
Summary:        Euclid programming language compiler
License:        GPL-3.0-or-later
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  redhat-rpm-config
Requires:       gcc

%if %{with emacs}
BuildRequires:  emacs(bin)
%endif

%description
A C17 implementation of the historical Euclid programming language.
The compiler translates Euclid to C and builds native programs with the
system C compiler. It includes checked value and ownership operations,
a header-based runtime, text and binary I/O, and an optional binary64
Real extension. Its machine interface has a documented limited profile.

%if %{with emacs}
%package -n emacs-euclid
Summary:        Emacs editing mode for Euclid
BuildArch:      noarch
Requires:       %{name} = %{version}-%{release}
Requires:       emacs-filesystem
Requires:       emacs(bin) >= %{_emacs_version}

%description -n emacs-euclid
Syntax highlighting, structural indentation, navigation and compilation
commands for Euclid source. No additional Lisp package is required.
%endif

%prep
%autosetup

%build
%set_build_flags
%make_build CC="%{__cc}" CFLAGS="%{build_cflags} -std=c17 -Wextra -Wpedantic" LDFLAGS="%{build_ldflags}" PREFIX="%{_prefix}" all install-build
%make_build CC="%{__cc}" CFLAGS="%{build_cflags} -std=c17 -Wextra -Wpedantic" LDFLAGS="%{build_ldflags}" PREFIX="%{_prefix}" check-build
%if %{with emacs}
%make_build -C emacs check
%endif

%install
%make_install PREFIX="%{_prefix}"
%if %{with emacs}
%make_install PREFIX="%{_prefix}" install-emacs
%endif

%check
%make_build check
%if %{with emacs}
%make_build -C emacs test
%endif

%files
%license %{_datadir}/licenses/%{name}/LICENSE
%dir %{_datadir}/licenses/%{name}
%doc %{_docdir}/%{name}
%{_bindir}/euclidc
%{_mandir}/man1/euclid.1*
%{_mandir}/man1/euclidc.1*
%dir %{_datadir}/%{name}
%{_datadir}/%{name}/runtime/

%if %{with emacs}
%files -n emacs-euclid
%{_emacs_sitelispdir}/euclid/
%{_emacs_sitestartdir}/euclid-init.el
%endif

%changelog
* Mon Dec 14 2026 Euclid project - 1.0.0-1
- Initial local packaging of the documented compiler profile.
- Include runtime headers, manuals, examples and an optional Emacs mode.
- Run the fast C-based package checks without Python or network access.
