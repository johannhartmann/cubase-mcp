const german = document.documentElement.lang === "de";
for (const button of document.querySelectorAll(".prompt button")) {
  if (!navigator.clipboard) continue;
  button.hidden = false;
  const text = button.previousElementSibling;
  const original = button.textContent;
  button.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(text.textContent);
      button.textContent = german ? "Kopiert ✓" : "Copied ✓";
    } catch {
      const selection = window.getSelection();
      selection.selectAllChildren(text);
      button.textContent = german ? "Jetzt manuell kopieren" : "Copy selected text";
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
      next.textContent = german ? "Weiter zur Installation →" : "Continue to setup →";
      a.closest("details, .downloads").after(follow);
      follow.hidden = false;
    });
  }
}
