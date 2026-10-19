(() => {
	const SELECTORS = {
		header: '[data-marketing-header]',
		menuButton: '[data-menu-toggle]',
		nav: '[data-marketing-nav]',
		dropdown: '[data-nav-dropdown]',
		dropdownButton: '[data-dropdown-toggle]'
	};

	const CLASSES = {
		menuOpen: 'is-menu-open',
		dropdownOpen: 'is-open',
		bodyMenuOpen: 'marketing-menu-open'
	};

	const mobileMediaQuery = window.matchMedia('(max-width: 991px)');
	const hoverMediaQuery = window.matchMedia('(hover: hover) and (pointer: fine)');

	const initMarketingHeader = () => {
		const header = document.querySelector(SELECTORS.header);
		if (!(header instanceof HTMLElement)) {
			return;
		}

		const menuButton = header.querySelector(SELECTORS.menuButton);
		const nav = header.querySelector(SELECTORS.nav);
		const dropdowns = Array.from(document.querySelectorAll(SELECTORS.dropdown)).filter(
			(dropdown) => dropdown instanceof HTMLElement
		);

		const setDropdownOpen = (dropdown, isOpen) => {
			const button = dropdown.querySelector(SELECTORS.dropdownButton);
			if (!(button instanceof HTMLElement)) {
				return;
			}

			dropdown.classList.toggle(CLASSES.dropdownOpen, isOpen);
			if (dropdown instanceof HTMLDetailsElement) {
				dropdown.open = isOpen;
			}
			button.setAttribute('aria-expanded', String(isOpen));
		};

		const closeDropdowns = (exceptDropdown = null) => {
			dropdowns.forEach((dropdown) => {
				if (dropdown === exceptDropdown) {
					return;
				}

				setDropdownOpen(dropdown, false);
			});
		};

		const setMenuOpen = (isOpen) => {
			header.classList.toggle(CLASSES.menuOpen, isOpen);
			document.body.classList.toggle(CLASSES.bodyMenuOpen, isOpen);

			if (menuButton instanceof HTMLButtonElement) {
				menuButton.setAttribute('aria-expanded', String(isOpen));
			}

			if (!isOpen) {
				closeDropdowns();
			}
		};

		dropdowns.forEach((dropdown) => {
			setDropdownOpen(dropdown, false);

			const button = dropdown.querySelector(SELECTORS.dropdownButton);
			if (!(button instanceof HTMLElement)) {
				return;
			}

			button.addEventListener('click', (event) => {
				// The same handler drives buttons and native disclosure summaries.
				if (dropdown instanceof HTMLDetailsElement) event.preventDefault();
				const isOpen = dropdown.classList.contains(CLASSES.dropdownOpen);
				closeDropdowns(dropdown);
				setDropdownOpen(dropdown, !isOpen);
			});

			dropdown.addEventListener('mouseenter', () => {
				if (!hoverMediaQuery.matches) {
					return;
				}

				closeDropdowns(dropdown);
				setDropdownOpen(dropdown, true);
			});

			dropdown.addEventListener('mouseleave', () => {
				if (!hoverMediaQuery.matches) {
					return;
				}

				const activeElement = document.activeElement;
				if (activeElement instanceof HTMLElement && dropdown.contains(activeElement)) {
					return;
				}

				setDropdownOpen(dropdown, false);
			});

			dropdown.addEventListener('focusout', (event) => {
				const nextFocused = event.relatedTarget;
				// Safari may blur the trigger without focusing a tapped link. Closing
				// here would hide the link before its click. Only a known focus
				// destination outside is an exit; outside clicks and Escape still close.
				if (!(nextFocused instanceof Node) || dropdown.contains(nextFocused)) {
					return;
				}

				setDropdownOpen(dropdown, false);
			});
		});

		if (menuButton instanceof HTMLButtonElement) {
			menuButton.addEventListener('click', () => {
				setMenuOpen(!header.classList.contains(CLASSES.menuOpen));
			});
		}

		if (nav instanceof HTMLElement) {
			nav.addEventListener('click', (event) => {
				if (!mobileMediaQuery.matches) {
					return;
				}

				const target = event.target;
				if (!(target instanceof Element) || !target.closest('a')) {
					return;
				}

				setMenuOpen(false);
			});
		}

		document.addEventListener('click', (event) => {
			const target = event.target;
			if (
				target instanceof Node &&
				(header.contains(target) || dropdowns.some((dropdown) => dropdown.contains(target)))
			) {
				return;
			}

			setMenuOpen(false);
		});

		document.addEventListener('keydown', (event) => {
			if (event.key !== 'Escape') {
				return;
			}

			setMenuOpen(false);
		});

		mobileMediaQuery.addEventListener('change', (event) => {
			if (!event.matches) {
				setMenuOpen(false);
			}
		});
	};

	if (document.readyState === 'loading') {
		document.addEventListener('DOMContentLoaded', initMarketingHeader, { once: true });
	} else {
		initMarketingHeader();
	}
})();
