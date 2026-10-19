document.addEventListener('DOMContentLoaded', () => {
	const prefersReducedMotion = () =>
		window.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches ?? false;

	const scroller = document.querySelector('[data-testimonials-scroller]');
	if (!scroller) return;

	const track = scroller.querySelector('.testimonials-track');
	const items = Array.from(scroller.querySelectorAll('[data-testimonial-item]'));
	const spacer = track?.querySelector('.testimonials-spacer') ?? null;
	const dots = Array.from(document.querySelectorAll('[data-testimonial-dot]'));

	if (items.length === 0 || dots.length === 0) return;

	let rafId = null;
	let activeIndex = -1;

	const getGap = () => {
		const el = track || scroller;
		const gap = parseFloat(getComputedStyle(el).columnGap || getComputedStyle(el).gap);
		return Number.isNaN(gap) ? 0 : gap;
	};

	const setActiveIndex = (index) => {
		if (index === activeIndex) return;
		if (index < 0 || index >= dots.length) return;
		activeIndex = index;
		dots.forEach((dot, i) => {
			const active = i === index;
			dot.classList.toggle('--active', active);
			if (active) dot.setAttribute('aria-current', 'true');
			else dot.removeAttribute('aria-current');
		});
	};

	const getTargetLeft = (item) => Math.max(0, item.offsetLeft - getGap());

	const updateSpacer = () => {
		if (!spacer) return;
		const last = items[items.length - 1];
		if (!last) return;
		const itemWidth = last.getBoundingClientRect().width;
		const scrollerWidth = scroller.getBoundingClientRect().width;
		const targetLeft = getTargetLeft(last);
		const contentEnd = last.offsetLeft + itemWidth;
		const extra = Math.max(0, targetLeft + scrollerWidth - contentEnd);
		spacer.style.width = `${extra}px`;
	};

	const updateActive = () => {
		rafId = null;
		updateSpacer();
		// Only add a keyboard stop when there is an actual scrollable row.
		const canScroll =
			['auto', 'scroll'].includes(getComputedStyle(scroller).overflowX) &&
			scroller.scrollWidth > scroller.clientWidth;
		if (canScroll) scroller.setAttribute('tabindex', '0');
		else scroller.removeAttribute('tabindex');
		const scrollLeft = scroller.scrollLeft;
		let bestIndex = 0;
		let bestDistance = Infinity;
		items.forEach((item, i) => {
			const d = Math.abs(getTargetLeft(item) - scrollLeft);
			if (d < bestDistance) {
				bestDistance = d;
				bestIndex = i;
			}
		});
		setActiveIndex(bestIndex);
	};

	const schedule = () => {
		if (rafId !== null) return;
		rafId = window.requestAnimationFrame(updateActive);
	};

	dots.forEach((dot, i) => {
		dot.addEventListener('click', () => {
			const item = items[i];
			if (!item) return;
			scroller.scrollTo({
				behavior: prefersReducedMotion() ? 'auto' : 'smooth',
				left: getTargetLeft(item)
			});
		});
	});

	scroller.addEventListener('scroll', schedule, { passive: true });
	window.addEventListener('resize', schedule);
	window.addEventListener('load', schedule);
	schedule();

	// Mouse drag
	let isDragging = false;
	let dragStartX = 0;
	let dragStartScrollLeft = 0;
	let didDrag = false;
	let suppressClick = false;

	const stopDragging = () => {
		if (!isDragging) return;
		isDragging = false;
		scroller.classList.remove('--dragging');
		suppressClick = didDrag;
	};

	scroller.addEventListener('mousedown', (e) => {
		if (e.button !== 0) return;
		isDragging = true;
		didDrag = false;
		suppressClick = false;
		dragStartX = e.pageX;
		dragStartScrollLeft = scroller.scrollLeft;
		scroller.classList.add('--dragging');
	});

	scroller.addEventListener('mousemove', (e) => {
		if (!isDragging) return;
		const delta = e.pageX - dragStartX;
		if (Math.abs(delta) > 6) didDrag = true;
		scroller.scrollLeft = dragStartScrollLeft - delta;
		e.preventDefault();
	});

	scroller.addEventListener('mouseleave', stopDragging);
	window.addEventListener('mouseup', stopDragging);

	scroller.addEventListener(
		'click',
		(e) => {
			if (!suppressClick) return;
			e.preventDefault();
			e.stopPropagation();
			suppressClick = false;
		},
		true
	);
});
