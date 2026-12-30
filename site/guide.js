for (const button of document.querySelectorAll(".prompt button")) {
  if (!navigator.clipboard) continue;
  button.hidden = false;
  const text = button.previousElementSibling;
  const original = button.textContent;
  button.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(text.textContent);
      button.textContent = "Copied ✓";
    } catch {
      const selection = window.getSelection();
      selection.selectAllChildren(text);
      button.textContent = "Copy selected text";
    }
    setTimeout(() => { button.textContent = original; }, 3500);
  });
}
function openSection() {
  const section = document.getElementById(location.hash.slice(1));
  if (section?.tagName === "DETAILS") {
    section.open = true;
    section.scrollIntoView();
  }
}
addEventListener("hashchange", openSection);
openSection();
const follow = document.querySelector("#follow");
if (follow) {
  const menu = document.querySelector(".downloads");
  if (/Mac/.test(navigator.platform) && !navigator.maxTouchPoints) menu.prepend(menu.querySelector(".mac"));
  for (const a of document.querySelectorAll(".download")) {
    a.addEventListener("click", () => {
      const next = follow.querySelector("a");
      next.href = a.dataset.next;
      next.textContent = "Continue to setup →";
      a.closest("details, .downloads").after(follow);
      follow.hidden = false;
    });
  }
}
const filter = document.querySelector("#filter");
if (filter) {
  const search = filter.querySelector("input");
  const kind = filter.querySelector("select");
  const groups = document.querySelectorAll("[data-kind]");
  const normalize = value => value.toLowerCase().normalize("NFD")
    .replace(/[\u0300-\u036f]/g, "").replace(/[-_]/g, " ");
  function update() {
    const words = normalize(search.value).trim().split(/\s+/);
    let total = 0;
    for (const group of groups) {
      let count = 0;
      const category = group.querySelector("h2").textContent;
      for (const row of group.querySelectorAll("li")) {
        const label = normalize([category, row.id, row.lastElementChild.textContent].join(" "));
        row.hidden = (kind.value !== "" && group.dataset.kind !== kind.value)
          || !words.every(word => label.includes(word));
        if (!row.hidden) count++;
      }
      group.hidden = !count;
      total += count;
    }
    filter.querySelector("output").textContent = total ?
      total + (" matches") :
      ("No results. Try another word.");
  }
  filter.addEventListener("input", update);
  filter.addEventListener("reset", () => requestAnimationFrame(update));
  filter.addEventListener("submit", event => event.preventDefault());
  filter.hidden = false;
  update();
}
