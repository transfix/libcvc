// VolumeLook (inc/cvc/gl/VolumeLook.h): a view's look on a volume's tables, in its order -- the
// view's transfer function over the node's data range (or an explicit domain), then one colour,
// then the opacity scaled -- on flat tables and on coupled points. No GL: it runs on any host.
//
// cvcpkg builds tests Release, where NDEBUG makes assert() expand to nothing. Undefine it.
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cvc/gl/VolumeLook.h>
#include <cvc/tf/model.h>
#include <vector>

using cvc::gl::VolumeLook;

namespace {

bool near(const std::vector<double> &a, const std::vector<double> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (std::fabs(a[i] - b[i]) > 1e-9)
      return false;
  return true;
}

} // namespace

int main() {
  const std::vector<double> color = {10.0, 0.0, 0.0, 0.0, 20.0, 1.0, 1.0, 1.0};
  const std::vector<double> opacity = {10.0, 0.0, 15.0, 0.4, 20.0, 0.8};

  // An empty look leaves the node's tables as they are.
  {
    VolumeLook l;
    assert(l.empty());
    std::vector<double> c = color, o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(near(c, color) && near(o, opacity));
  }
  // The view's transfer function replaces the tables, its auto domain over the node's range.
  {
    VolumeLook l;
    l.has_tf = true;
    l.tf = cvc::tf::model::preset("hot");
    assert(!l.empty());
    std::vector<double> c = color, o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(near(c, cvc::tf::color_table(l.tf, 10.0, 20.0)));
    assert(near(o, cvc::tf::opacity_table(l.tf, 10.0, 20.0)));
    assert(c.front() == 10.0 && c[c.size() - 4] == 20.0);
    // An explicit domain is the model's own.
    l.tf.domain.automatic = false;
    l.tf.domain.min = 0.0;
    l.tf.domain.max = 100.0;
    c = color;
    o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(c.front() == 0.0 && c[c.size() - 4] == 100.0);
    // A fully transparent model gives no tables: the renderers' "no transfer function" path.
    l.tf = cvc::tf::model::preset("isolines");
    c = color;
    o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(c.empty() && o.empty());
  }
  // One colour: every colour point in it, the opacity kept.
  {
    VolumeLook l;
    l.has_color = true;
    l.color = {0.2, 0.8, 1.0};
    std::vector<double> c = color, o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(near(c, {10.0, 0.2, 0.8, 1.0, 20.0, 0.2, 0.8, 1.0}) && near(o, opacity));
  }
  // The opacity: every point scaled, and clamped to 1.
  {
    VolumeLook l;
    l.opacity = 0.5;
    std::vector<double> c = color, o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(near(c, color) && near(o, {10.0, 0.0, 15.0, 0.2, 20.0, 0.4}));
    l.opacity = 2.0;
    o = opacity;
    l.apply(c, o, 10.0, 20.0);
    assert(near(o, {10.0, 0.0, 15.0, 0.8, 20.0, 1.0}));
  }
  // All three, in order: the transfer function, then the colour, then the opacity.
  {
    VolumeLook l;
    l.has_tf = true;
    l.tf = cvc::tf::model::preset("grayscale");
    l.has_color = true;
    l.color = {1.0, 0.0, 0.0};
    l.opacity = 0.5;
    std::vector<double> c = color, o = opacity;
    l.apply(c, o, 0.0, 1.0);
    std::vector<double> wc = cvc::tf::color_table(l.tf, 0.0, 1.0);
    std::vector<double> wo = cvc::tf::opacity_table(l.tf, 0.0, 1.0);
    for (std::size_t i = 0; i + 3 < wc.size(); i += 4)
      wc[i + 1] = 1.0, wc[i + 2] = 0.0, wc[i + 3] = 0.0;
    for (std::size_t i = 0; i + 1 < wo.size(); i += 2)
      wo[i + 1] *= 0.5;
    assert(near(c, wc) && near(o, wo));
  }
  // Coupled points: split, restyled and merged back at the union of their values.
  {
    VolumeLook l;
    l.opacity = 0.5;
    std::vector<double> p = {0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.5, 0.25, 1.0};
    l.apply_coupled(p, 0.0, 1.0);
    assert(near(p, {0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.5, 0.25, 0.5}));
    l.opacity = -1.0;
    l.has_color = true;
    l.color = {0.0, 1.0, 0.0};
    l.apply_coupled(p, 0.0, 1.0);
    assert(near(p, {0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 0.5}));
    // A transfer function of the view's own: its colour and opacity nodes at their own values.
    VolumeLook t;
    t.has_tf = true;
    t.tf = cvc::tf::model::preset("hot");
    std::vector<double> q = p;
    t.apply_coupled(q, 0.0, 1.0);
    const std::vector<double> ct = cvc::tf::color_table(t.tf, 0.0, 1.0);
    assert(q.size() % 5 == 0 && q.size() / 5 >= ct.size() / 4);
    for (std::size_t i = 0; i + 4 < q.size(); i += 5) { // each point the model sampled there
      float rgb[3];
      t.tf.color_at(q[i], rgb);
      assert(std::fabs(q[i + 1] - rgb[0]) < 1e-5 && std::fabs(q[i + 3] - rgb[2]) < 1e-5);
      assert(std::fabs(q[i + 4] - t.tf.alpha_at(q[i])) < 1e-5);
    }
    // An empty look leaves coupled points alone.
    std::vector<double> r = p;
    VolumeLook().apply_coupled(r, 0.0, 1.0);
    assert(r == p);
  }
  // One RGBA sample: the colour, then the opacity.
  {
    VolumeLook l;
    l.has_color = true;
    l.color = {0.1, 0.2, 0.3};
    l.opacity = 0.5;
    float r = 1.f, g = 1.f, b = 1.f, a = 0.8f;
    l.restyle(r, g, b, a);
    assert(std::fabs(r - 0.1f) < 1e-6f && std::fabs(g - 0.2f) < 1e-6f &&
           std::fabs(b - 0.3f) < 1e-6f && std::fabs(a - 0.4f) < 1e-6f);
  }
  // Equality: what it does, field by field.
  {
    VolumeLook a, b;
    assert(a == b);
    b.opacity = 0.5;
    assert(a != b);
    a.opacity = 0.5;
    a.has_tf = b.has_tf = true;
    a.tf = cvc::tf::model::preset("hot");
    b.tf = cvc::tf::model::preset("cool");
    assert(a != b);
    b.tf = a.tf;
    assert(a == b);
    a.color = {0.0, 0.0, 0.0}; // unset colour: its value means nothing
    assert(a == b);
  }
  std::printf("cvcgl_volume_look: all assertions passed\n");
  return 0;
}
